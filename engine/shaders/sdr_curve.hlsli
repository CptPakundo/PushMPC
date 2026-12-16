// What the core's SDR to HDR stage (sdr_curve.hlsl) and the DirectShow filter's output shaders (filter_output.hlsl) share: PQ, the curve, the limiter's
// statistics, the output dither. The parameters come from logic/hdr/sdr_curve.h.
// SMPTE ST 2084 (PQ)
#define PQ_M1 0.1593017578125
#define PQ_M2 78.84375
#define PQ_C1 0.8359375
#define PQ_C2 18.8515625
#define PQ_C3 18.6875
// the dither's integer hash (Wang) and its second draw
#define HASH_X 1973u
#define HASH_Y 9277u
#define HASH_K 26699u
#define HASH_XOR 61u
#define HASH_MUL 9u
#define HASH_SECOND 101u
#define DITHER_B 3u
// BT.709 luminance; its share in the light the gain is taken on (the rest: the brightest channel)
#define KR_709 0.2126
#define KG_709 0.7152
#define KB_709 0.0722
#define LUMA_SHARE (2.0 / 3.0)
static const float3x3 M709to2020 = { 0.6274, 0.3293, 0.0433, 0.0691, 0.9195, 0.0114, 0.0164, 0.0880, 0.8956 };
float3 PqOetf(float3 y) { float3 p = pow(max(y, 0.0), PQ_M1); return pow((PQ_C1 + PQ_C2 * p) / (1.0 + PQ_C3 * p), PQ_M2); }
float3 PqEotf(float3 e) { float3 p = pow(saturate(e), 1.0 / PQ_M2); return pow(max(p - PQ_C1, 0.0) / (PQ_C2 - PQ_C3 * p), 1.0 / PQ_M1); }
// PushMPC's SDR to HDR curve: a display-referred, hue-preserving highlight shoulder.
// Pumbo's AutoHDR form (github.com/Filoppi/PumboAutoHDR; Luma's PumboAutoHDR()): the extra light k * pow((x - t) / (1 - t), p)
// above the shoulder start t, nothing below it (the low range stays at plain SDR levels, as ITU-R BT.2446 method B's
// protected range); paper white per ITU-R BT.2408 (203 cd/m2 unless the display is dim). Decode: a pure power (2.2; never
// piecewise sRGB). The gain is taken on s = lerp(max(R,G,B), Y, 2/3) and blended 15 % towards the same curve per channel
// (a little highlight saturation); BT.709 primaries are kept (no gamut expansion). k = 0 is BT.2408's direct mapping.
// a = (decode power, paper white cd/m2, k = M - 1 after the limiter, shoulder start t); b = (shoulder power p, per-channel share, dither on, unused)
float CurveShoulder(float x, float4 a, float4 b) { return pow(saturate((x - a.w) / (1.0 - a.w)), b.x); }
float CurveGain(float x, float4 a, float4 b) { return x > 1e-6 ? 1.0 + a.z * CurveShoulder(x, a, b) / x : 1.0; }
float CurveLuma(float3 L) { return dot(L, float3(KR_709, KG_709, KB_709)); }
float CurveLight(float3 L, float Y) { return lerp(max(L.r, max(L.g, L.b)), Y, LUMA_SHARE); }
float3 SdrCurve(float3 c, float4 a, float4 b) {
    const float3 L = pow(saturate(c), a.x);
    const float Y = CurveLuma(L);
    const float s = CurveLight(L, Y);
    const float3 g = lerp(CurveGain(s, a, b).xxx, float3(CurveGain(L.r, a, b), CurveGain(L.g, a, b), CurveGain(L.b, a, b)), b.y);
    return PqOetf(max(mul(M709to2020, L * g * a.y), 0.0) / 10000.0);
}
// The limiter's sums of one pixel (x 1024, to be cut to whole numbers): the extra light at k = 1, the light, the signal (for scene changes)
float3 SdrCurveSums(float3 c, float4 a, float4 b) {
    const float3 L = pow(c, a.x);
    const float Y = CurveLuma(L);
    const float s = CurveLight(L, Y);
    const float e = s > 1e-6 ? Y * CurveShoulder(s, a, b) / s : 0.0;
    return float3(min(e, 4.0) * 1024.0 + 0.5, Y * 1024.0 + 0.5, CurveLuma(c) * 1024.0 + 0.5);
}
float Hash01(uint2 p, uint k) { uint h = p.x * HASH_X + p.y * HASH_Y + k * HASH_K; h = (h ^ HASH_XOR) ^ (h >> 16); h *= HASH_MUL; h ^= h >> 4; h *= 0x27d4eb2du; h ^= h >> 15; return float(h) * (1.0 / 4294967296.0); }
float Tpdf(uint2 p, uint k) { return Hash01(p, k) + Hash01(p, k + HASH_SECOND) - 1.0; }
float3 Dither3(uint2 p) { return float3(Tpdf(p, 1u), Tpdf(p, 2u), Tpdf(p, DITHER_B)); }
