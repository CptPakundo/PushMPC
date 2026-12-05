// TEST ONLY (P393, grain merge part R7a-1; no host sets it and it is no user setting): PUSHMPC_TEST_GRAIN_MERGE.
// GPU compose + residual-weighted 3-frame merge on P010 luma (R16_UINT views, 10-bit codes << 6), a port of the offline
// reference's compose()/wmerge() (unwarped neighbours; flow + warp is part R7b). Not wired into the frame path yet.
// R7b-1 (P434): GmWarp = the reference's warp_bic (Keys a = -0.5, coordinate clamp then tap clamp, x inner / y outer float sums) of a codes
// texture by a per-pixel flow (R32G32_FLOAT fy, fx) into R32_FLOAT. Compiled with the define GM_WSF the merge passes read W0/W1 as float
// (warped neighbours); without it the R7a path (codes in) is unchanged. Gt always stays codes.
// Per pixel: band = digitize(gauss2(Gt, 1), 192/320/448/576/704); sD = table[band]; for each neighbour k (t-1, t+1):
// r_k = gauss2(W_k - Gt, 1), e_k = gauss2(r_k^2, 2), w_k = v / (v + max(0, e_k - sD^2)), v = sD^2 / 2, w_k = 0 if |r_k| > 3 sD;
// out = (Gt + w_0 W_0 + w_1 W_1) / (1 + w_0 + w_1). sD 0 => out = Gt exactly. gauss2 = separable, clamp-to-edge, radius round(3 sigma).
#pragma once
#include <cmath>
#include <cstring>

namespace pushmpc::grainmerge {

// Knob: exactly "1" = on; anything else (or unset) = off.
inline bool KnobOn(const char* v) { return v && std::strcmp(v, "1") == 0; }

// Constant buffer layout (matches cbuffer GM in kHlsl). 16-byte rows.
struct Consts {
    float k1[8][4];    // gauss sigma 1 taps (7) in .x
    float k2[16][4];   // gauss sigma 2 taps (13) in .x
    float s2[8][4];    // per band: .x = sD^2, .y = sD^2 / 2, .z = 3 sD, .w = sD
    unsigned W, H, pad0, pad1;
};

// numpy pairwise_sum order for n <= 128 (as the reference), so the float taps match the reference bit for bit.
inline double NpSum(const double* a, int n)
{
    if (n < 8) { double r = 0; for (int i = 0; i < n; ++i) r += a[i]; return r; }
    double r[8]; for (int k = 0; k < 8; ++k) r[k] = a[k]; int i = 8;
    for (; i < n - (n % 8); i += 8) for (int k = 0; k < 8; ++k) r[k] += a[i + k];
    double res = ((r[0] + r[1]) + (r[2] + r[3])) + ((r[4] + r[5]) + (r[6] + r[7])); for (; i < n; ++i) res += a[i]; return res;
}
inline void GaussTaps(double sg, float* out, int& n)
{
    int r = (int)(3 * sg + 0.5); n = 2 * r + 1; double kd[32];
    for (int i = 0; i < n; ++i) { double x = (i - r) / sg; kd[i] = std::exp(-0.5 * (x * x)); }
    double s = NpSum(kd, n); for (int i = 0; i < n; ++i) out[i] = (float)(kd[i] / s);
}
inline Consts MakeConsts(const double sD[6], unsigned W, unsigned H)
{
    Consts c{}; float t[32]; int n = 0;
    GaussTaps(1.0, t, n); for (int i = 0; i < n; ++i) c.k1[i][0] = t[i];
    GaussTaps(2.0, t, n); for (int i = 0; i < n; ++i) c.k2[i][0] = t[i];
    for (int b = 0; b < 6; ++b) { c.s2[b][0] = (float)(sD[b] * sD[b]); c.s2[b][1] = (float)(sD[b] * sD[b] / 2); c.s2[b][2] = (float)(3.0 * sD[b]); c.s2[b][3] = (float)sD[b]; }
    c.W = W; c.H = H; return c;
}
inline bool AllZero(const double sD[6]) { for (int b = 0; b < 6; ++b) if (sD[b] != 0) return false; return true; }

// Four compute passes, 8x8 groups, one entry point each:
//  GmH1: T1 = horizontal sigma-1 of (Gt, W0 - Gt, W1 - Gt)          (Gt/W0/W1: R16_UINT, code = v >> 6)
//  GmV1: T2 = vertical sigma-1 of T1 -> (g, r0, r1)
//  GmH2: T3 = horizontal sigma-2 of (r0^2, r1^2)
//  GmV2: e = vertical sigma-2 of T3; band, weights, merge; Out = clamp(round(out), 0, 1023) << 6
//  GmWarp (R7b): Wo = warp_bic(Ns, Fl); with GM_WSF the passes above take Wo-style float W0/W1.
inline const char* kHlsl = R"HLSL(
cbuffer GM : register(b0) { float4 K1[8]; float4 K2[16]; float4 SB[8]; uint W, H, p0, p1; };
Texture2D<uint>   Gt : register(t0);
#ifdef GM_WSF
Texture2D<float>  W0 : register(t1);
Texture2D<float>  W1 : register(t2);
#define CW(t, p) (t[p])
#else
Texture2D<uint>   W0 : register(t1);
Texture2D<uint>   W1 : register(t2);
#define CW(t, p) Cd(t, p)
#endif
Texture2D<float4> Ti : register(t3);
Texture2D<float4> T2 : register(t4);
RWTexture2D<float4> To : register(u0);
RWTexture2D<uint>   Out : register(u1);
int2 C2(int x, int y) { return int2(clamp(x, 0, (int)W - 1), clamp(y, 0, (int)H - 1)); }
float Cd(Texture2D<uint> t, int2 p) { return (float)(t[p] >> 6); }
Texture2D<uint>   Ns : register(t5);   // GmWarp source (codes << 6)
Texture2D<float2> Fl : register(t6);   // GmWarp flow: .x = dy, .y = dx (source position = pixel + flow)
RWTexture2D<float> Wo : register(u2);  // GmWarp out
float Keys(float t)
{
    t = abs(t); precise float t2 = t * t; precise float t3 = t2 * t;
    if (t <= 1.0f) { precise float v = (1.5f * t3 - 2.5f * t2) + 1.0f; return v; }
    if (t < 2.0f) { precise float v = ((-0.5f * t3 + 2.5f * t2) - 4.0f * t) + 2.0f; return v; }
    return 0.0f;
}
[numthreads(8, 8, 1)] void GmWarp(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    float2 f = Fl[id.xy];
    precise float sy = (float)id.y + f.x; precise float sx = (float)id.x + f.y;
    sy = clamp(sy, 0.0f, (float)(H - 1)); sx = clamp(sx, 0.0f, (float)(W - 1));
    float fy = floor(sy), fx = floor(sx); int y0 = (int)fy, x0 = (int)fx; precise float ty = sy - fy; precise float tx = sx - fx;
    float wy[4], wx[4];
    [unroll] for (int k = 0; k < 4; ++k) { wy[k] = Keys(ty - (float)(k - 1)); wx[k] = Keys(tx - (float)(k - 1)); }
    precise float o = 0.0f;
    [unroll] for (int i = 0; i < 4; ++i) { int yy = clamp(y0 + i - 1, 0, (int)H - 1); precise float a = 0.0f;
        [unroll] for (int j = 0; j < 4; ++j) { precise float m = wx[j] * Cd(Ns, int2(clamp(x0 + j - 1, 0, (int)W - 1), yy)); a = a + m; }
        precise float mo = wy[i] * a; o = o + mo; }
    Wo[id.xy] = o;
}
[numthreads(8, 8, 1)] void GmH1(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    precise float a = 0.0f, b = 0.0f, c = 0.0f;
    [unroll] for (int i = 0; i < 7; ++i) { int2 p = C2((int)id.x + i - 3, (int)id.y); float g = Cd(Gt, p);
        float d0 = CW(W0, p) - g; float d1 = CW(W1, p) - g; float k = K1[i].x;
        a = a + (k * g); b = b + (k * d0); c = c + (k * d1); }
    To[id.xy] = float4(a, b, c, 0.0f);
}
[numthreads(8, 8, 1)] void GmV1(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    precise float4 a = 0.0f;
    [unroll] for (int i = 0; i < 7; ++i) { float4 v = Ti[C2((int)id.x, (int)id.y + i - 3)]; a = a + (K1[i].x * v); }
    To[id.xy] = float4(a.xyz, 0.0f);
}
[numthreads(8, 8, 1)] void GmH2(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    precise float a = 0.0f, b = 0.0f;
    [unroll] for (int i = 0; i < 13; ++i) { float4 v = Ti[C2((int)id.x + i - 6, (int)id.y)]; float k = K2[i].x;
        precise float q0 = v.y * v.y; precise float q1 = v.z * v.z; a = a + (k * q0); b = b + (k * q1); }
    To[id.xy] = float4(a, b, 0.0f, 0.0f);
}
[numthreads(8, 8, 1)] void GmV2(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    precise float e0 = 0.0f, e1 = 0.0f;
    [unroll] for (int i = 0; i < 13; ++i) { float4 v = Ti[C2((int)id.x, (int)id.y + i - 6)]; float k = K2[i].x; e0 = e0 + (k * v.x); e1 = e1 + (k * v.y); }
    float4 gr = T2[id.xy]; int2 p = int2(id.xy); uint gt = Gt[p];
    float g = gr.x; int b = 0;
    if (g >= 192.0f) b = 1; if (g >= 320.0f) b = 2; if (g >= 448.0f) b = 3; if (g >= 576.0f) b = 4; if (g >= 704.0f) b = 5;
    float4 s = SB[b];
    if (s.w == 0.0f) { Out[p] = gt; return; }
    precise float w0 = s.y / (s.y + max(0.0f, e0 - s.x)); if (!(abs(gr.y) <= s.z)) w0 = 0.0f;
    precise float w1 = s.y / (s.y + max(0.0f, e1 - s.x)); if (!(abs(gr.z) <= s.z)) w1 = 0.0f;
    float G = (float)(gt >> 6);
    precise float o = G + (w0 * CW(W0, p)); precise float d = 1.0f + w0;
    o = o + (w1 * CW(W1, p)); d = d + w1;
    float r = clamp(round(o / d), 0.0f, 1023.0f);
    Out[p] = ((uint)r) << 6;
}
)HLSL";

} // namespace pushmpc::grainmerge
