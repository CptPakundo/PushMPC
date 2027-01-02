// Colour vision assist for a PQ pixel of which one channel all but cancels out: light in two numbers of 32 bits, some 46 bits together. The matrix takes one bright light from another there, and of 32 bits
// alone what is left is their rounding: up to 0.01 cd/m2 beside 10000, which PQ shows as several codes. Few pixels of a film come here (Cancels), the others go by colour_vision.hlsli.
// A number is hi + lo, hi the nearest 32-bit one. Nothing here may be fused or put in another order: `precise`. tests/contract/colour_vision.cpp runs this very text.
// Needs sdr_curve.hlsli before it (PQ's numbers). A pass over a picture of R'G'B': SeenSurely, in colour_vision.hlsli's place, with that text before this one and SEEN_SURELY defined
#define SURE_SPLIT 4097.0     // 2^12 + 1: cuts a 32-bit number into two halves whose products are exact
#define SURE_LN2_HI 0.693147182464599609375
#define SURE_LN2_LO -1.904654323148236017e-09
#define SURE_HALVES 6         // e^x: x is halved so often, and the result squared
#define SURE_PER 64.0         // 2^SURE_HALVES
#define SURE_THREE 6.0        // 3!, 4!: the last of its series
#define SURE_FOUR 24.0
#define SURE_BIAS 127         // of a 32-bit number's power of two, above its SURE_MANTISSA bits
#define SURE_MANTISSA 23
#define SURE_LEAST 1e-6       // a signal below it: no light to speak of
#define SURE_CHANNELS 3
#define SURE_SHARE 1024.0     // of the lights that are added up: what is left below it has lost too much
float2 SureOf(float a, float b) { precise const float s = a + b; precise const float e = b - (s - a); return float2(s, e); }   // |a| >= |b|
float2 SureSum(float a, float b) { precise const float s = a + b; precise const float t = s - a; precise const float e = (a - (s - t)) + (b - t); return float2(s, e); }
float2 SureTimes(float a, float b) {
    precise const float p = a * b; precise const float ca = SURE_SPLIT * a, cb = SURE_SPLIT * b; precise const float ah = ca - (ca - a), bh = cb - (cb - b); precise const float al = a - ah, bl = b - bh;
    precise const float e = ((ah * bh - p) + ah * bl + al * bh) + al * bl; return float2(p, e);
}
float2 SureAdd(float2 a, float2 b) { const float2 s = SureSum(a.x, b.x); precise const float e = s.y + (a.y + b.y); return SureOf(s.x, e); }
float2 SureMul(float2 a, float2 b) { const float2 p = SureTimes(a.x, b.x); precise const float e = p.y + (a.x * b.y + a.y * b.x); return SureOf(p.x, e); }
float2 SureDiv(float2 a, float2 b) { precise const float q = a.x / b.x; const float2 p = SureMul(b, float2(q, 0.0)); const float2 left = SureAdd(a, float2(-p.x, -p.y)); precise const float e = left.x / b.x; return SureOf(q, e); }
float2 SureExp(float2 x) {
    const float k = floor(x.x / SURE_LN2_HI + 0.5); const float2 whole = SureMul(float2(SURE_LN2_HI, SURE_LN2_LO), float2(-k, 0.0)); float2 r = SureAdd(x, whole); r = float2(r.x / SURE_PER, r.y / SURE_PER);
    const float2 square = SureMul(r, r); precise const float rest = r.x * r.x * r.x * (1.0 / SURE_THREE + r.x / SURE_FOUR); float2 s = SureAdd(SureAdd(r, float2(square.x * 0.5, square.y * 0.5)), float2(rest, 0.0));   // e^r - 1
    for (int i = 0; i < SURE_HALVES; ++i) s = SureAdd(float2(2.0 * s.x, 2.0 * s.y), SureMul(s, s));
    const float2 e = SureAdd(float2(1.0, 0.0), s); const float by = asfloat(uint(int(k) + SURE_BIAS) << SURE_MANTISSA); return float2(e.x * by, e.y * by);
}
float2 SureLn(float2 x) { const float y = log(x.x); const float2 e = SureExp(float2(y, 0.0)); const float2 left = SureAdd(x, float2(-e.x, -e.y)); precise const float d = left.x / e.x; return SureSum(y, d - d * d * 0.5); }
float2 SurePow(float2 x, float one) { return SureExp(SureDiv(SureLn(x), float2(one, 0.0))); }   // x to 1 / one
// a PQ signal's light, 1 = the brightest there is
float2 SureLight(float2 v) {
    float2 x = v; if (v.x < SURE_LEAST) return float2(0.0, 0.0);
    for (int i = 0; i < 2; ++i) {   // a loop, as below: a shader's compiler writes each call out where it stands
        x = SurePow(x, i == 0 ? PQ_M2 : PQ_M1); if (i == 1) break;
        const float2 above = SureAdd(x, float2(-PQ_C1, 0.0)); if (above.x <= 0.0) return float2(0.0, 0.0);
        x = SureDiv(above, SureAdd(float2(PQ_C2, 0.0), SureMul(x, float2(-PQ_C3, 0.0))));
    }
    return x;
}
float2 SureCut(float2 v) { if (v.x < 0.0) return float2(0.0, 0.0); if (v.x >= 1.0) return float2(1.0, 0.0); return v; }   // what a screen shows of it
// whether any of a pixel's new lights (is) is next to nothing beside what it is made of (l)
bool Cancels(float3 is, float3 l) { const float least = max(l.x, max(l.y, l.z)) / SURE_SHARE; return abs(is.x) < least || abs(is.y) < least || abs(is.z) < least; }
// a pixel's new signal. v0, v1, v2: its own, R'G'B' in two numbers each
float3 SeenSureOf(float2 v0, float2 v1, float2 v2, float4 r0, float4 r1, float4 r2) {
    float2 lit0 = float2(0.0, 0.0), lit1 = lit0, lit2 = lit0;   // what each row has come to
    for (int i = 0; i < SURE_CHANNELS; ++i) {
        float2 v = v0; if (i == 1) v = v1; if (i == 2) v = v2; const float2 light = SureLight(SureCut(v));
        lit0 = SureAdd(lit0, SureMul(light, float2(i == 0 ? r0.x : i == 1 ? r0.y : r0.z, 0.0))); lit1 = SureAdd(lit1, SureMul(light, float2(i == 0 ? r1.x : i == 1 ? r1.y : r1.z, 0.0))); lit2 = SureAdd(lit2, SureMul(light, float2(i == 0 ? r2.x : i == 1 ? r2.y : r2.z, 0.0)));
    }
    return saturate(PqOetf(float3(lit0.x, lit1.x, lit2.x)));
}
// the same of its codes, yuv. rgb, low: FilmRgb's numbers in two; codes: black, what white is above it, no colour, the colour's whole swing
float3 SeenSure(float3 yuv, float4 rgb, float4 low, float4 codes, float4 r0, float4 r1, float4 r2) {
    const float2 l = SureDiv(float2(yuv.x - codes.x, 0.0), float2(codes.y, 0.0)), cb = SureDiv(float2(yuv.y - codes.z, 0.0), float2(codes.w, 0.0)), cr = SureDiv(float2(yuv.z - codes.z, 0.0), float2(codes.w, 0.0));
    return SeenSureOf(SureAdd(l, SureMul(float2(rgb.x, low.x), cr)), SureAdd(l, SureAdd(SureMul(float2(rgb.y, low.y), cb), SureMul(float2(rgb.z, low.z), cr))), SureAdd(l, SureMul(float2(rgb.w, low.w), cb)), r0, r1, r2);
}
#ifdef SEEN_SURELY
float3 SeenSurely(float3 v, float4 r0, float4 r1, float4 r2) {
    float3 shown = SeenApart(v, r0, r1, r2); if ((uint)r0.w != LIGHT_PQ || (v.r == v.g && v.g == v.b)) return shown;
    const float3 l = SeenPqLight(v);
    [branch] if (Cancels(SeenLight(l, r0, r1, r2), l)) shown = SeenSureOf(float2(v.r, 0.0), float2(v.g, 0.0), float2(v.b, 0.0), r0, r1, r2);
    return shown;
}
#endif
