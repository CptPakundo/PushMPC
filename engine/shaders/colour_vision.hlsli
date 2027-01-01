// Colour vision assist, the one text of its rule for every shader (logic/picture/colour_vision.h: what it is, and its numbers): the picture's value as light, the matrix, and back.
// Needs sdr_curve.hlsli and light.hlsli before it.
// rows: Numbers; the last of each row: how the picture holds light (light.hlsli LIGHT_*). A grey is handed on as it came, to the last bit
float3 SeenApart(float3 v, float4 r0, float4 r1, float4 r2) {
    if (v.r == v.g && v.g == v.b) return v;
    const uint how = (uint)r0.w; const float3 l = ToLight(v, how);
    const float3 is = ToShown(float3(dot(r0.xyz, l), dot(r1.xyz, l), dot(r2.xyz, l)), how);
    return how == LIGHT_LINEAR ? is : saturate(is);
}
