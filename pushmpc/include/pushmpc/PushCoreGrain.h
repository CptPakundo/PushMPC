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
#include <complex>
#include <cstring>
#include <utility>
#include <vector>

namespace pushmpc::grainmerge {

// Knob: exactly "1" = on; anything else (or unset) = off.
inline bool KnobOn(const char* v) { return v && std::strcmp(v, "1") == 0; }

// P528: GmCut / GmV2 cut constants (cbuffer row CA, CD, CN, CK): a block is active iff a block mean > kCutAct; changed iff |mean(Gt) - mean(Wk)| > kCutDiff;
// a centre is a cut vs Wk iff kCutNum * changed > kCutDen * active (0.30 as an exact integer ratio). The host read-back uses the same values.
inline constexpr float kCutAct = 72.0f, kCutDiff = 16.0f; inline constexpr unsigned kCutNum = 10, kCutDen = 3;
inline bool CutTrip(unsigned active, unsigned changed) { return active && 1ull * kCutNum * changed > 1ull * kCutDen * active; }
// Constant buffer layout (matches cbuffer GM in kHlsl). 16-byte rows.
struct Consts {
    float k1[8][4];    // gauss sigma 1 taps (7) in .x
    float k2[16][4];   // gauss sigma 2 taps (13) in .x
    float s2[8][4];    // per band: .x = sD^2, .y = sD^2 / 2, .z = 3 sD, .w = sD
    unsigned W, H, pad0, pad1;   // P529: pad0 = the host cut count the levels belong to (HLSL p0), pad1 = epoch gate on (p1)
    float cutAct, cutDiff; unsigned cutNum, cutDen;   // P528: the cut constants (kCut*)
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
    c.W = W; c.H = H; c.cutAct = kCutAct; c.cutDiff = kCutDiff; c.cutNum = kCutNum; c.cutDen = kCutDen; return c;
}
inline bool AllZero(const double sD[6]) { for (int b = 0; b < 6; ++b) if (sD[b] != 0) return false; return true; }
// P551 (user 12-06): the merge strength = kGrainMergeStrengthScale x the meter's published level, applied to the WHOLE sD (MakeConsts derives
// sD^2, sD^2/2, 3 sD and sD from it). P547: 0.5 best on 10 of 12 cases and never below no removal; 1.0 fell below it on light grain over detail.
// The one place the scale lives; levelOut / Levels() stay the measured level (logs, tables, restore-grain). asIs: a TEST sD (pinned knob or the
// test default without the meter) is the strength itself.
inline constexpr double kGrainMergeStrengthScale = 0.5;
inline void MergeStrength(const double lv[6], bool asIs, double sD[6]) { for (int b = 0; b < 6; ++b) sD[b] = asIs ? lv[b] : kGrainMergeStrengthScale * lv[b]; }

// Four compute passes, 8x8 groups, one entry point each:
//  GmH1: T1 = horizontal sigma-1 of (Gt, W0 - Gt, W1 - Gt)          (Gt/W0/W1: R16_UINT, code = v >> 6)
//  GmV1: T2 = vertical sigma-1 of T1 -> (g, r0, r1)
//  GmH2: T3 = horizontal sigma-2 of (r0^2, r1^2)
//  GmV2: e = vertical sigma-2 of T3; band, weights, merge; Out = clamp(round(out), 0, 1023) << 6
//  GmWarp (R7b): Wo = warp_bic(Ns, Fl); with GM_WSF the passes above take Wo-style float W0/W1.
//  P566 (N6): with GM_NV12 the textures are NV12 luma (R8_UINT, 8-bit codes): Cd() = code << 2 (10-bit units, so bands, cut constants and sD
//  stay as they are); GmV2 Out = clamp(round((o / d) * 0.25), 0, 255); passthrough = the raw 8-bit code. Without GM_NV12 the P010 text is unchanged.
inline const char* kHlsl = R"HLSL(
cbuffer GM : register(b0) { float4 K1[8]; float4 K2[16]; float4 SB[8]; uint W, H, p0, p1; float CA, CD; uint CN, CK; };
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
#ifdef GM_NV12
float Cd(Texture2D<uint> t, int2 p) { return (float)(t[p] << 2); }   // P566 (N6): 8-bit NV12 luma (R8_UINT) in 10-bit code units (x4, exact)
#else
float Cd(Texture2D<uint> t, int2 p) { return (float)(t[p] >> 6); }
#endif
Texture2D<uint>   Ns : register(t5);   // GmWarp source (codes << 6)
Texture2D<float2> Fl : register(t6);   // GmWarp flow: .x = dy, .y = dx (source position = pixel + flow)
RWTexture2D<float> Wo : register(u2);  // GmWarp out
// P527 (cut safety Step 1 (i)): whole-frame cut statistic. GmCut: one 16x16 group per block of the active picture; block means of Gt, W0, W1
// (codes); active iff any mean > CA (72 = 64 + 8, black bars masked); changed vs Wk iff |mean(Gt) - mean(Wk)| > CD (16); InterlockedAdd into Cc
// (0 active, 1 changed vs W0, 2 changed vs W1; cleared each merge). GmV2 reads it as Cf: CN x changed > CK x active (10, 3) on either side => Out = Gt.
Buffer<uint>   Cf : register(t7);
RWBuffer<uint> Cc : register(u3);
groupshared float GsG[256], GsA[256], GsB[256];
#ifdef GM_SHIFT
StructuredBuffer<float4> S0 : register(t8);   // P641g: the sub-pixel GPU phasecorr seed {sy, sx} (PcSub) of W0 (t-1) / W1 (t+1)
StructuredBuffer<float4> S1 : register(t9);
#ifdef GM_WSF
float Bl0(float x, float y) { float fx = floor(x), fy = floor(y), ax = x - fx, ay = y - fy; int ix = (int)fx, iy = (int)fy;
    return lerp(lerp(CW(W0, C2(ix, iy)), CW(W0, C2(ix + 1, iy)), ax), lerp(CW(W0, C2(ix, iy + 1)), CW(W0, C2(ix + 1, iy + 1)), ax), ay); }
float Bl1(float x, float y) { float fx = floor(x), fy = floor(y), ax = x - fx, ay = y - fy; int ix = (int)fx, iy = (int)fy;
    return lerp(lerp(CW(W1, C2(ix, iy)), CW(W1, C2(ix + 1, iy)), ax), lerp(CW(W1, C2(ix, iy + 1)), CW(W1, C2(ix + 1, iy + 1)), ax), ay); }
#else
float Bl0(float x, float y) { float fx = floor(x), fy = floor(y), ax = x - fx, ay = y - fy; int ix = (int)fx, iy = (int)fy;
    return lerp(lerp(Cd(W0, C2(ix, iy)), Cd(W0, C2(ix + 1, iy)), ax), lerp(Cd(W0, C2(ix, iy + 1)), Cd(W0, C2(ix + 1, iy + 1)), ax), ay); }
float Bl1(float x, float y) { float fx = floor(x), fy = floor(y), ax = x - fx, ay = y - fy; int ix = (int)fx, iy = (int)fy;
    return lerp(lerp(Cd(W1, C2(ix, iy)), Cd(W1, C2(ix + 1, iy)), ax), lerp(Cd(W1, C2(ix, iy + 1)), Cd(W1, C2(ix + 1, iy + 1)), ax), ay); }
#endif
#endif
[numthreads(16, 16, 1)] void GmCut(uint3 id : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
    bool inside = id.x < W && id.y < H;
#ifdef GM_SHIFT
    float4 sd = float4(S0[0].x, S0[0].y, S1[0].x, S1[0].y);   // P641g: neighbour k bilinear at pixel + its sub-pixel phasecorr seed (sy, sx), taps clamped
    GsG[gi] = inside ? Cd(Gt, int2(id.xy)) : 0.0f; GsA[gi] = inside ? Bl0((float)id.x + sd.y, (float)id.y + sd.x) : 0.0f; GsB[gi] = inside ? Bl1((float)id.x + sd.w, (float)id.y + sd.z) : 0.0f;
#else
    GsG[gi] = inside ? Cd(Gt, int2(id.xy)) : 0.0f; GsA[gi] = inside ? CW(W0, int2(id.xy)) : 0.0f; GsB[gi] = inside ? CW(W1, int2(id.xy)) : 0.0f;
#endif
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint k = 128; k > 0; k >>= 1) { if (gi < k) { GsG[gi] += GsG[gi + k]; GsA[gi] += GsA[gi + k]; GsB[gi] += GsB[gi + k]; } GroupMemoryBarrierWithGroupSync(); }
    if (gi != 0) return;
    float n = (float)(min(16u, W - gid.x * 16u) * min(16u, H - gid.y * 16u));
    float mg = GsG[0] / n, ma = GsA[0] / n, mb = GsB[0] / n;
    if (!(mg > CA || ma > CA || mb > CA)) return;
    uint o; InterlockedAdd(Cc[0], 1u, o);
    if (abs(mg - ma) > CD) InterlockedAdd(Cc[1], 1u, o);
    if (abs(mg - mb) > CD) InterlockedAdd(Cc[2], 1u, o);
}
// P529: GmEpoch (1 thread, after GmCut): Cc[3] = the persistent cut epoch (never cleared per merge; cleared with the host count on a discontinuity);
// +1 on a trip vs W0 (the host CutTrip rule). GmV2 passes the centre through while p1 (enable) and Cf[3] != p0 (the host count its levels belong to).
[numthreads(1, 1, 1)] void GmEpoch(uint3 id : SV_DispatchThreadID) { uint a = Cc[0]; if (a > 0u && CN * Cc[1] > CK * a) Cc[3] = Cc[3] + 1u; }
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
    { uint ca = Cf[0]; if (ca > 0u && (CN * Cf[1] > CK * ca || CN * Cf[2] > CK * ca)) { Out[p] = gt; return; } }   // P527: cut => passthrough
    if (p1 != 0u && Cf[3] != p0) { Out[p] = gt; return; }   // P529: GPU cut epoch ahead of the host count the levels belong to (read-back lag) => passthrough
    float g = gr.x; int b = 0;
    if (g >= 192.0f) b = 1; if (g >= 320.0f) b = 2; if (g >= 448.0f) b = 3; if (g >= 576.0f) b = 4; if (g >= 704.0f) b = 5;
    float4 s = SB[b];
    if (s.w == 0.0f) { Out[p] = gt; return; }
    precise float w0 = s.y / (s.y + max(0.0f, e0 - s.x)); if (!(abs(gr.y) <= s.z)) w0 = 0.0f;
    precise float w1 = s.y / (s.y + max(0.0f, e1 - s.x)); if (!(abs(gr.z) <= s.z)) w1 = 0.0f;
#ifdef GM_NV12
    float G = (float)(gt << 2);
    precise float o = G + (w0 * CW(W0, p)); precise float d = 1.0f + w0;
    o = o + (w1 * CW(W1, p)); d = d + w1;
    precise float q = o / d; precise float q4 = q * 0.25f;   // P566 (N6): 8-bit output = round(q / 4) (x 0.25 exact), the only new quantisation
    float r = clamp(round(q4), 0.0f, 255.0f);
    Out[p] = (uint)r;
#else
    float G = (float)(gt >> 6);
    precise float o = G + (w0 * CW(W0, p)); precise float d = 1.0f + w0;
    o = o + (w1 * CW(W1, p)); d = d + w1;
    float r = clamp(round(o / d), 0.0f, 1023.0f);
    Out[p] = ((uint)r) << 6;
#endif
}
)HLSL";

// R7b-2 (P438): one search level of the reference block-match align (REG16, S 8) as separate compute passes (own cbuffer, kHlslAlign;
// kHlsl above is unchanged). Float images (R32_FLOAT), tile grid NY x NX = (H/8 - 1) x (W/8 - 1), candidate field R32G32_FLOAT (.x dy, .y dx).
//  GaGaussH / GaGaussV: gauss2 sigma 1 (clamp-to-edge, a = a + k*v in tap order); GaBmean: 2x2 box mean (((a+b)+c)+d)/4, out dims in H, W.
//  GaWarpBil: Ao = warp_bil(Bn, pix(Pc)) (bilinear field from tile centres i*8 + 7.5, coordinate clamp, x0/y0 <= W-2/H-2).
//  GaBlock: Bq[q][by][bx] = sum over the 8x8 block of (A - Bn(shifted by offset q, clamped))^2, float, y outer / x inner.
//  GaPick: per tile cost(q) = ((b00 + b10) + b01) + b11 + PEN (dy^2 + dx^2), centre * BIAS; argmin strict <, first wins; second best;
//          para (sub-pixel, only if DOPARA); Fc = Pc + d (+ para); candidate pick: Best = Fc if CI == 0 or bc < Best.bc (strict, first wins).
//          Call[t] = (k, bc, sc, 0). PEN = 1e-3 + lam * 256 (lam 0 at the coarsest level and in refine passes), BIAS 0.98 in levels, 1.0 in refine.
//  GaMed3: Fm = 3x3 median (clamped) of Best's field per component.
// R7b-3a (P442): chaining the levels. Fm holds the previous (coarser) level's field, PNY x PNX tiles.
//  GaMedian: one group of 1024, bitonic sort per component of Fm (PNY*PNX <= 1024), median as the reference medianf (even n: (a+b)/2),
//            Gm[0] = 2 * median. GaCand: candidate CI of the current level into Po (R32G32_FLOAT): 0 = interp(Fm) x2 (tile centres
//            ys = 4i + 3.5 on the coarse grid), 1 = nearest (round half even) x2, 2 = Gm[0]. Coarsest level: candidate = zero field.
// R7b-3b (P445): the 2 refine passes and the per-pixel flow. GaField: Po = field (CI 0: Fm after med3, CI 1: Best .yz after a pick), NY x NX.
//  GaWarpBic: Ao = warp_bic(Bn, pix(Pc)) (Keys a -0.5, coordinate clamp then tap clamp, x inner / y outer, float). A refine pass is then
//  GaBlock + GaPick with R 1, lam 0 (PEN 1e-3), BIAS 1.0, DOPARA 1, CI 0, Pc = the current field: Best .yz = (F + d) + para.
//  GaPix: Po (H x W) = pix(Pc) + (SY, SX), the integer phasecorr seed (source position = pixel + flow).
struct AlignConsts {
    float kg[8][4];               // gauss sigma 1 taps (7) in .x
    unsigned H, W, NY, NX;        // level dims (GaBmean: output dims), tile grid
    int R, CI, DOPARA, pad0;      // search radius, candidate index, para on/off
    float PEN, BIAS;
    unsigned PNY, PNX;            // previous level tile grid (GaMedian / GaCand)
    float SY, SX;                 // integer seed added by GaPix
    unsigned pc0, pc1;
    unsigned OY, OX, pa1, pa2;    // P515: origin of the tile in Su (GaCodesIn, added after the clamp; 0 = the crop itself), padding
};
inline AlignConsts MakeAlignConsts(unsigned H, unsigned W, int R, double lam, double bias, int ci, bool para)
{
    AlignConsts c{}; float t[32]; int n = 0; GaussTaps(1.0, t, n); for (int i = 0; i < n; ++i) c.kg[i][0] = t[i];
    c.H = H; c.W = W; c.NY = H / 8 - 1; c.NX = W / 8 - 1; c.R = R; c.CI = ci; c.DOPARA = para ? 1 : 0;
    c.PEN = (float)(1e-3 + lam * 256.0); c.BIAS = (float)bias; c.PNY = (H / 2) / 8 - 1; c.PNX = (W / 2) / 8 - 1; return c;
}
inline const char* kHlslAlign = R"HLSL(
cbuffer GA : register(b0) { float4 KG[8]; uint H, W, NY, NX; int R, CI, DOPARA, pa0; float PEN, BIAS; uint PNY, PNX; float SY, SX; uint pc0, pc1; uint OY, OX, pa1, pa2; };
Texture2D<float>  A  : register(t0);
Texture2D<float>  Bn : register(t1);
Texture2D<float2> Pc : register(t2);
RWTexture2D<float> Ao : register(u0);
#ifdef GA_DOUBLE
RWStructuredBuffer<uint2>  Bq   : register(u1);
RWStructuredBuffer<uint2>  Wd   : register(u7);
double LdW(uint i) { uint2 v = Wd[i]; return asdouble(v.x, v.y); }
double LdB(uint i) { uint2 v = Bq[i]; return asdouble(v.x, v.y); }
#else
RWStructuredBuffer<float>  Bq   : register(u1);
#endif
RWStructuredBuffer<float4> Call : register(u2);
RWStructuredBuffer<float4> Best : register(u3);
RWStructuredBuffer<float2> Fm   : register(u4);
RWTexture2D<float2>        Po   : register(u5);
RWStructuredBuffer<float2> Gm   : register(u6);
[numthreads(8, 8, 1)] void GaGaussH(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    precise float a = 0.0f;
    [unroll] for (int i = 0; i < 7; ++i) a = a + KG[i].x * A[int2(clamp((int)id.x + i - 3, 0, (int)W - 1), (int)id.y)];
    Ao[id.xy] = a;
}
[numthreads(8, 8, 1)] void GaGaussV(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    precise float a = 0.0f;
    [unroll] for (int i = 0; i < 7; ++i) a = a + KG[i].x * A[int2((int)id.x, clamp((int)id.y + i - 3, 0, (int)H - 1))];
    Ao[id.xy] = a;
}
[numthreads(8, 8, 1)] void GaBmean(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    int2 p = int2(id.xy) * 2;
    precise float s = ((A[p] + A[p + int2(1, 0)]) + A[p + int2(0, 1)]) + A[p + int2(1, 1)];
    Ao[id.xy] = s / 4.0f;
}
float2 PixF(int y, int x)
{
    precise float cy = ((float)y - 7.5f) / 8.0f, cx = ((float)x - 7.5f) / 8.0f;
    int y0 = clamp((int)floor(cy), 0, (int)NY - 1), y1 = clamp(y0 + 1, 0, (int)NY - 1), x0 = clamp((int)floor(cx), 0, (int)NX - 1), x1 = clamp(x0 + 1, 0, (int)NX - 1);
    precise float a = clamp(cy - (float)y0, 0.0f, 1.0f), b = clamp(cx - (float)x0, 0.0f, 1.0f), ma = 1.0f - a, mb = 1.0f - b;
    precise float2 f = ((Pc[int2(x0, y0)] * ma * mb + Pc[int2(x0, y1)] * a * mb) + Pc[int2(x1, y0)] * ma * b) + Pc[int2(x1, y1)] * a * b;
    return f;
}
[numthreads(8, 8, 1)] void GaWarpBil(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    float2 f = PixF((int)id.y, (int)id.x);
    precise float sy = clamp((float)id.y + f.x, 0.0f, (float)(H - 1)), sx = clamp((float)id.x + f.y, 0.0f, (float)(W - 1));
    int y0 = min((int)floor(sy), (int)H - 2), x0 = min((int)floor(sx), (int)W - 2);
#ifdef GA_DOUBLE
    double one = (double)1.0f; precise double ay = (double)sy - (double)(float)y0; precise double ax = (double)sx - (double)(float)x0;
    precise double my = one - ay; precise double mx = one - ax;
    precise double o = (((double)Bn[int2(x0, y0)] * my) * mx + ((double)Bn[int2(x0, y0 + 1)] * ay) * mx) + ((double)Bn[int2(x0 + 1, y0)] * my) * ax;
    o = o + ((double)Bn[int2(x0 + 1, y0 + 1)] * ay) * ax;
    uint lo, hi; asuint(o, lo, hi); Wd[id.y * W + id.x] = uint2(lo, hi);
#else
    precise float ay = sy - (float)y0, ax = sx - (float)x0;
    precise float o = ((Bn[int2(x0, y0)] * (1.0f - ay) * (1.0f - ax) + Bn[int2(x0, y0 + 1)] * ay * (1.0f - ax)) + Bn[int2(x0 + 1, y0)] * (1.0f - ay) * ax) + Bn[int2(x0 + 1, y0 + 1)] * ay * ax;
    Ao[id.xy] = o;
#endif
}
[numthreads(8, 8, 1)] void GaBlock(uint3 id : SV_DispatchThreadID)
{
    uint BY = H / 8, BX = W / 8; if (id.x >= BX || id.y >= BY) return;
    int n = 2 * R + 1, q = (int)id.z, dy = q / n - R, dx = q % n - R;
#ifdef GA_DOUBLE
    precise double s = (double)0.0f;
    for (int yy = 0; yy < 8; ++yy) { int y = (int)id.y * 8 + yy, ys = clamp(y + dy, 0, (int)H - 1);
        for (int xx = 0; xx < 8; ++xx) { int x = (int)id.x * 8 + xx, xs = clamp(x + dx, 0, (int)W - 1);
            if (pa0 == 0) { precise double d = (double)A[int2(x, y)] - LdW((uint)ys * W + (uint)xs); precise double qd = d * d; s = s + qd; }
            else { precise float d = A[int2(x, y)] - Bn[int2(xs, ys)]; precise float qf = d * d; s = s + (double)qf; } } }
    uint lo, hi; asuint(s, lo, hi); Bq[((uint)q * BY + id.y) * BX + id.x] = uint2(lo, hi);
#else
    precise float s = 0.0f;
    for (int yy = 0; yy < 8; ++yy) { int y = (int)id.y * 8 + yy, ys = clamp(y + dy, 0, (int)H - 1);
        for (int xx = 0; xx < 8; ++xx) { int x = (int)id.x * 8 + xx; precise float d = A[int2(x, y)] - Bn[int2(clamp(x + dx, 0, (int)W - 1), ys)]; s = s + d * d; } }
    Bq[((uint)q * BY + id.y) * BX + id.x] = s;
#endif
}
// P562 B1: GaBlockS = GaBlock's sums (float set only, R <= 8), one 8x8 group per 8x8 blocks: the clamped Bn window (64 + 2R)^2 once in groupshared
// (row stride 89, +1 pad per 8 columns: conflict-free), the thread's 64 A pixels in registers, all offsets q in one dispatch (4 interleaved sums).
// Each sum keeps GaBlock's exact order (y outer, x inner, s = s + d * d, precise): bit-identical Bq. Window (wy, wx) = Bn[clamp(X0 + wx), clamp(Y0 + wy)].
#ifndef GA_DOUBLE
groupshared float GbW[80 * 89];
[numthreads(8, 8, 1)] void GaBlockS(uint3 id : SV_DispatchThreadID, uint3 gt : SV_GroupThreadID, uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
    uint BY = H / 8, BX = W / 8; int n = 2 * R + 1, nn = n * n, ww = 64 + 2 * R;
    int X0 = (int)gid.x * 64 - R, Y0 = (int)gid.y * 64 - R;
    for (int i = (int)gi; i < ww * ww; i += 64) { int wy = i / ww, wx = i % ww;
        GbW[wy * 89 + wx + (wx >> 3)] = Bn[int2(clamp(X0 + wx, 0, (int)W - 1), clamp(Y0 + wy, 0, (int)H - 1))]; }
    GroupMemoryBarrierWithGroupSync();
    if (id.x >= BX || id.y >= BY) return;
    float a[64];
    [unroll] for (int ay = 0; ay < 8; ++ay) { [unroll] for (int ax = 0; ax < 8; ++ax) a[ay * 8 + ax] = A[int2((int)id.x * 8 + ax, (int)id.y * 8 + ay)]; }
    int ry = (int)gt.y * 8, rx = (int)gt.x * 8;
    for (int q0 = 0; q0 < nn; q0 += 4) {
        int q1 = min(q0 + 1, nn - 1), q2 = min(q0 + 2, nn - 1), q3 = min(q0 + 3, nn - 1);
        int r0 = ry + q0 / n, r1 = ry + q1 / n, r2 = ry + q2 / n, r3 = ry + q3 / n, c0 = rx + q0 % n, c1 = rx + q1 % n, c2 = rx + q2 % n, c3 = rx + q3 % n;
        precise float s0 = 0.0f, s1 = 0.0f, s2 = 0.0f, s3 = 0.0f;
        [unroll] for (int yy = 0; yy < 8; ++yy) { [unroll] for (int xx = 0; xx < 8; ++xx) { float av = a[yy * 8 + xx];
            int e0 = c0 + xx, e1 = c1 + xx, e2 = c2 + xx, e3 = c3 + xx;
            precise float d0 = av - GbW[(r0 + yy) * 89 + e0 + (e0 >> 3)]; s0 = s0 + d0 * d0;
            precise float d1 = av - GbW[(r1 + yy) * 89 + e1 + (e1 >> 3)]; s1 = s1 + d1 * d1;
            precise float d2 = av - GbW[(r2 + yy) * 89 + e2 + (e2 >> 3)]; s2 = s2 + d2 * d2;
            precise float d3 = av - GbW[(r3 + yy) * 89 + e3 + (e3 >> 3)]; s3 = s3 + d3 * d3; } }
#ifdef GA_BLK_PERTURB
        s0 = asfloat(asuint(s0) + 1u); s1 = asfloat(asuint(s1) + 1u); s2 = asfloat(asuint(s2) + 1u); s3 = asfloat(asuint(s3) + 1u);   // P564 TEST ONLY negative control: +1 ulp
#endif
        Bq[((uint)q0 * BY + id.y) * BX + id.x] = s0;
        if (q0 + 1 < nn) Bq[((uint)(q0 + 1) * BY + id.y) * BX + id.x] = s1;
        if (q0 + 2 < nn) Bq[((uint)(q0 + 2) * BY + id.y) * BX + id.x] = s2;
        if (q0 + 3 < nn) Bq[((uint)(q0 + 3) * BY + id.y) * BX + id.x] = s3;
    }
}
#endif
float Cost(int q, uint tx, uint ty)
{
    uint BY = H / 8, BX = W / 8, o = (uint)q * BY * BX; int n = 2 * R + 1, dy = q / n - R, dx = q % n - R;
#ifdef GA_DOUBLE
    double b00 = LdB(o + ty * BX + tx), b10 = LdB(o + (ty + 1) * BX + tx), b01 = LdB(o + ty * BX + tx + 1), b11 = LdB(o + (ty + 1) * BX + tx + 1);
    precise double pen = asdouble(pc0, pc1) * (double)(float)(dy * dy + dx * dx);
    precise float v;
    if (pa0 == 0) { precise double c = ((b00 + b10) + b01) + b11; precise double cp = c + pen; v = (float)cp; }
    else { precise float c = (((float)b00 + (float)b10) + (float)b01) + (float)b11; precise float cp = c + (float)pen; v = cp; }
#else
    precise float c = ((Bq[o + ty * BX + tx] + Bq[o + (ty + 1) * BX + tx]) + Bq[o + ty * BX + tx + 1]) + Bq[o + (ty + 1) * BX + tx + 1];
    precise float v = c + PEN * (float)(dy * dy + dx * dx);
#endif
    if (q == R * n + R) v = v * BIAS;
    return v;
}
float ParaF(float mm, float pp, float c)
{
    precise float den = (mm - 2.0f * c) + pp;
    if (!(den > 1.0f && c > 0.0f)) return 0.0f;
#ifdef GA_DOUBLE
    precise float num = 0.5f * (mm - pp); precise double qd = (double)num / (double)max(den, 1e-9f); precise float r = (float)qd;
#else
    precise float r = 0.5f * (mm - pp) / max(den, 1e-9f);
#endif
    return clamp(r, -0.5f, 0.5f);
}
[numthreads(8, 8, 1)] void GaPick(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= NX || id.y >= NY) return;
    int n = 2 * R + 1, nn = n * n, k = 0; float bv = Cost(0, id.x, id.y);
    for (int q = 1; q < nn; ++q) { float v = Cost(q, id.x, id.y); if (v < bv) { bv = v; k = q; } }
    float sv = asfloat(0x7f800000u); for (int q2 = 0; q2 < nn; ++q2) if (q2 != k) { float v = Cost(q2, id.x, id.y); if (v < sv) sv = v; }
    int jy = k / n, jx = k % n, n2 = 2 * R, jyc = clamp(jy, 1, n2 - 1), jxc = clamp(jx, 1, n2 - 1);
    float2 p = float2(0.0f, 0.0f);
    if (DOPARA != 0) { float c = Cost(jyc * n + jxc, id.x, id.y);
        if (jy > 0 && jy < n2) p.x = ParaF(Cost((jyc - 1) * n + jxc, id.x, id.y), Cost((jyc + 1) * n + jxc, id.x, id.y), c);
        if (jx > 0 && jx < n2) p.y = ParaF(Cost(jyc * n + jxc - 1, id.x, id.y), Cost(jyc * n + jxc + 1, id.x, id.y), c); }
    precise float2 fc = Pc[int2(id.xy)] + float2((float)(jy - R), (float)(jx - R));
    if (DOPARA != 0) fc = fc + p;
    uint t = id.y * NX + id.x;
    Call[t] = float4((float)k, bv, sv, 0.0f);
    if (CI == 0 || bv < Best[t].x) Best[t] = float4(bv, fc.x, fc.y, 0.0f);
}
// P564 A2: GaPickP = GaPick with GA_PK_L lanes per cell (64 / GA_PK_L cells per 64-thread group; float set only). Each lane scans q = lane, lane + L, ...
// (lane-local first min, strict <), then a group-shared tree reduce with the lowest index on ties = the serial strict-< first min (no NaN costs);
// the second best = min over q != k (order-free: no NaN, no -0); lane 0 then does GaPick's parabola and writes. Cost() unchanged: bit-identical Call/Best.
// Groups: linear index gid.y * 32768 + gid.x.
#ifndef GA_DOUBLE
#ifndef GA_PK_L
#define GA_PK_L 64
#endif
groupshared float GpV[64];
groupshared int GpK[64];
[numthreads(64, 1, 1)] void GaPickP(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
    const uint L = GA_PK_L, cpg = 64 / GA_PK_L, lane = gi % L, base = gi - lane;
    uint cell = (gid.y * 32768u + gid.x) * cpg + gi / L; bool ok = cell < NX * NY;
    uint tx = ok ? cell % NX : 0, ty = ok ? cell / NX : 0;
    int n = 2 * R + 1, nn = n * n, k = 0x7fffffff; float bv = asfloat(0x7f800000u);
    if (ok) { for (int q = (int)lane; q < nn; q += (int)L) { float v = Cost(q, tx, ty); if (k == 0x7fffffff || v < bv) { bv = v; k = q; } } }
    GpV[gi] = bv; GpK[gi] = k;
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint s = L / 2; s > 0; s >>= 1) {
        if (lane < s) { float v2 = GpV[gi + s]; int k2 = GpK[gi + s]; float v1 = GpV[gi]; int k1 = GpK[gi];
            if (v2 < v1 || (v2 == v1 && k2 < k1)) { GpV[gi] = v2; GpK[gi] = k2; } }
        GroupMemoryBarrierWithGroupSync(); }
    bv = GpV[base]; k = GpK[base];
    GroupMemoryBarrierWithGroupSync();
    float sv = asfloat(0x7f800000u);
    if (ok) { for (int q2 = (int)lane; q2 < nn; q2 += (int)L) if (q2 != k) { float v = Cost(q2, tx, ty); if (v < sv) sv = v; } }
    GpV[gi] = sv;
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint s2 = L / 2; s2 > 0; s2 >>= 1) {
        if (lane < s2) { float v2 = GpV[gi + s2]; if (v2 < GpV[gi]) GpV[gi] = v2; }
        GroupMemoryBarrierWithGroupSync(); }
    sv = GpV[base];
    if (!ok || lane != 0) return;
    int jy = k / n, jx = k % n, n2 = 2 * R, jyc = clamp(jy, 1, n2 - 1), jxc = clamp(jx, 1, n2 - 1);
    float2 p = float2(0.0f, 0.0f);
    if (DOPARA != 0) { float c = Cost(jyc * n + jxc, tx, ty);
        if (jy > 0 && jy < n2) p.x = ParaF(Cost((jyc - 1) * n + jxc, tx, ty), Cost((jyc + 1) * n + jxc, tx, ty), c);
        if (jx > 0 && jx < n2) p.y = ParaF(Cost(jyc * n + jxc - 1, tx, ty), Cost(jyc * n + jxc + 1, tx, ty), c); }
    precise float2 fc = Pc[int2(tx, ty)] + float2((float)(jy - R), (float)(jx - R));
    if (DOPARA != 0) fc = fc + p;
    uint t = ty * NX + tx;
    Call[t] = float4((float)k, bv, sv, 0.0f);
    if (CI == 0 || bv < Best[t].x) Best[t] = float4(bv, fc.x, fc.y, 0.0f);
}
#endif
[numthreads(8, 8, 1)] void GaMed3(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= NX || id.y >= NY) return;
    float2 o;
    [unroll] for (int c = 0; c < 2; ++c) { float w[9]; int i = 0;
        for (int a = -1; a <= 1; ++a) for (int b = -1; b <= 1; ++b) { float4 v = Best[(uint)clamp((int)id.y + a, 0, (int)NY - 1) * NX + (uint)clamp((int)id.x + b, 0, (int)NX - 1)]; w[i++] = c == 0 ? v.y : v.z; }
        for (int s = 1; s < 9; ++s) { float x = w[s]; int j = s - 1; while (j >= 0 && w[j] > x) { w[j + 1] = w[j]; --j; } w[j + 1] = x; }
        o[c] = w[4]; }
    Fm[id.y * NX + id.x] = o;
}
groupshared float gsv[1024];
#ifdef GA_MED_EXACT
// P588g TEST ONLY (PUSHMPC_TEST_GRAIN_MERGE_MEDIAN=exact with FULL=1): the EXACT median of all PNY*PNX tiles of Fm (any N), one group of 1024:
// radix select on order-preserving float keys (4 passes x 8 bits, group-shared histogram, thread 0 scans the 256 bins), k = n/2 (+ n/2-1 for even n),
// m = medianf (even n: (a+b)/2), Gm[0] = 2 * m. Values equal the reference's std::sort median (only -0 vs +0 order may differ).
groupshared uint gmh[256]; groupshared uint gms[2];
uint GaMedKey(float f) { uint u = asuint(f); return (u & 0x80000000u) ? ~u : (u | 0x80000000u); }
float GaMedVal(uint k) { return asfloat((k & 0x80000000u) ? (k & 0x7fffffffu) : ~k); }
float GaMedSel(uint n, uint kth, int c, uint i)
{
    uint pre = 0, msk = 0, k = kth;
    for (int sh = 24; sh >= 0; sh -= 8) {
        if (i < 256) gmh[i] = 0;
        GroupMemoryBarrierWithGroupSync();
        for (uint t = i; t < n; t += 1024) { uint key = GaMedKey(c == 0 ? Fm[t].x : Fm[t].y); if ((key & msk) == pre) InterlockedAdd(gmh[(key >> (uint)sh) & 255u], 1u); }
        GroupMemoryBarrierWithGroupSync();
        if (i == 0) { uint acc = 0, b = 0; for (; b < 255u; ++b) { uint h = gmh[b]; if (acc + h > k) break; acc += h; } gms[0] = b; gms[1] = k - acc; }
        GroupMemoryBarrierWithGroupSync();
        pre |= gms[0] << (uint)sh; k = gms[1]; msk |= 255u << (uint)sh;
        GroupMemoryBarrierWithGroupSync();
    }
    return GaMedVal(pre);
}
[numthreads(1024, 1, 1)] void GaMedian(uint3 id : SV_GroupThreadID)
{
    uint n = PNY * PNX, i = id.x; float2 md;
    [unroll] for (int c = 0; c < 2; ++c) {
        float hi = GaMedSel(n, n / 2, c, i);
        precise float m = hi;
        if ((n & 1u) == 0u) { float lo = GaMedSel(n, n / 2 - 1, c, i); precise float s = (lo + hi) / 2.0f; m = s; }
        md[c] = 2.0f * m; }
    if (i == 0) Gm[0] = md;
}
#else
[numthreads(1024, 1, 1)] void GaMedian(uint3 id : SV_GroupThreadID)
{
#ifdef GA_MED_STRIDE
    // P560 TEST ONLY stand-in (PUSHMPC_TEST_GRAIN_MERGE_FULL=1): the median of a strided subsample Fm[i * st], st = pa1 (>= 1), n = ceil(N / st) <= 1024
    uint st = max(pa1, 1u), n = (PNY * PNX + st - 1) / st, i = id.x; float2 md;
    [unroll] for (int c = 0; c < 2; ++c) {
        gsv[i] = i < n ? (c == 0 ? Fm[i * st].x : Fm[i * st].y) : asfloat(0x7f800000u);
#else
    uint n = PNY * PNX, i = id.x; float2 md;
    [unroll] for (int c = 0; c < 2; ++c) {
        gsv[i] = i < n ? (c == 0 ? Fm[i].x : Fm[i].y) : asfloat(0x7f800000u);
#endif
        GroupMemoryBarrierWithGroupSync();
        for (uint k = 2; k <= 1024; k <<= 1) for (uint j = k >> 1; j > 0; j >>= 1) {
            uint l = i ^ j;
            if (l > i) { float a = gsv[i], b = gsv[l]; bool up = (i & k) == 0; if (up ? (a > b) : (a < b)) { gsv[i] = b; gsv[l] = a; } }
            GroupMemoryBarrierWithGroupSync(); }
        precise float m = (n & 1u) ? gsv[n / 2] : (gsv[n / 2 - 1] + gsv[n / 2]) / 2.0f;
        md[c] = 2.0f * m;
        GroupMemoryBarrierWithGroupSync(); }
    if (i == 0) Gm[0] = md;
}
#endif
[numthreads(8, 8, 1)] void GaCand(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= NX || id.y >= NY) return;
    float2 o;
    precise float cy = ((float)id.y * 4.0f + 3.5f - 7.5f) / 8.0f, cx = ((float)id.x * 4.0f + 3.5f - 7.5f) / 8.0f;
    if (CI == 0) {
        int y0 = clamp((int)floor(cy), 0, (int)PNY - 1), y1 = clamp(y0 + 1, 0, (int)PNY - 1), x0 = clamp((int)floor(cx), 0, (int)PNX - 1), x1 = clamp(x0 + 1, 0, (int)PNX - 1);
        precise float a = clamp(cy - (float)y0, 0.0f, 1.0f), b = clamp(cx - (float)x0, 0.0f, 1.0f), ma = 1.0f - a, mb = 1.0f - b;
        precise float2 f = ((Fm[y0 * PNX + x0] * ma * mb + Fm[y1 * PNX + x0] * a * mb) + Fm[y0 * PNX + x1] * ma * b) + Fm[y1 * PNX + x1] * a * b;
        o = 2.0f * f;
    } else if (CI == 1) {
        int iy = clamp((int)round(cy), 0, (int)PNY - 1), ix = clamp((int)round(cx), 0, (int)PNX - 1);
        o = 2.0f * Fm[iy * PNX + ix];
    } else o = Gm[0];
    Po[id.xy] = o;
}
[numthreads(8, 8, 1)] void GaField(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= NX || id.y >= NY) return;
    uint t = id.y * NX + id.x;
    Po[id.xy] = CI == 0 ? Fm[t] : Best[t].yz;
}
float KeysA(float t)
{
    t = abs(t); precise float t2 = t * t; precise float t3 = t2 * t;
    if (t <= 1.0f) { precise float v = (1.5f * t3 - 2.5f * t2) + 1.0f; return v; }
    if (t < 2.0f) { precise float v = ((-0.5f * t3 + 2.5f * t2) - 4.0f * t) + 2.0f; return v; }
    return 0.0f;
}
#ifdef GA_DOUBLE
float KeysD(double t)
{
    if (t < (double)0.0f) t = -t; precise double t2 = t * t; precise double t3 = t2 * t;
    if (t <= (double)1.0f) { precise double v = ((double)1.5f * t3 - (double)2.5f * t2) + (double)1.0f; return (float)v; }
    if (t < (double)2.0f) { precise double v = (((double)(-0.5f) * t3 + (double)2.5f * t2) - (double)4.0f * t) + (double)2.0f; return (float)v; }
    return 0.0f;
}
#endif
[numthreads(8, 8, 1)] void GaWarpBic(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    float2 f = PixF((int)id.y, (int)id.x);
    precise float sy = (float)id.y + f.x; precise float sx = (float)id.x + f.y;
    sy = clamp(sy, 0.0f, (float)(H - 1)); sx = clamp(sx, 0.0f, (float)(W - 1));
    float fy = floor(sy), fx = floor(sx); int y0 = (int)fy, x0 = (int)fx; precise float ty = sy - fy; precise float tx = sx - fx;
    float wy[4], wx[4];
#ifdef GA_DOUBLE
    [unroll] for (int k = 0; k < 4; ++k) { wy[k] = KeysD((double)ty - (double)(float)(k - 1)); wx[k] = KeysD((double)tx - (double)(float)(k - 1)); }
#else
    [unroll] for (int k = 0; k < 4; ++k) { wy[k] = KeysA(ty - (float)(k - 1)); wx[k] = KeysA(tx - (float)(k - 1)); }
#endif
    precise float o = 0.0f;
    [unroll] for (int i = 0; i < 4; ++i) { int yy = clamp(y0 + i - 1, 0, (int)H - 1); precise float a = 0.0f;
        [unroll] for (int j = 0; j < 4; ++j) { precise float m = wx[j] * Bn[int2(clamp(x0 + j - 1, 0, (int)W - 1), yy)]; a = a + m; }
        precise float mo = wy[i] * a; o = o + mo; }
    Ao[id.xy] = o;
}
// R7b-5e-2b (P476): GA_SD_SEED: the integer seed comes from the GPU phasecorr Sd buffer at t4 (asint .xy; int -> float exact, |seed| <= 256)
#ifdef GA_SD_SEED
StructuredBuffer<uint4> SdIn : register(t4);
float2 SeedYX() { uint4 v = SdIn[0]; return float2((float)asint(v.x), (float)asint(v.y)); }
#else
float2 SeedYX() { return float2(SY, SX); }
#endif
[numthreads(8, 8, 1)] void GaPix(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    precise float2 f = PixF((int)id.y, (int)id.x) + SeedYX();
    Po[id.xy] = f;
}
// R7b-4 (P449): GaQuarterMean: Ao (H x W = input / 4) = 4x4 block means of A (row-major sum, / 16), the phasecorr input.
[numthreads(8, 8, 1)] void GaQuarterMean(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    precise float s = 0.0f;
    [unroll] for (int a = 0; a < 4; ++a) [unroll] for (int b = 0; b < 4; ++b) s = s + A[int2(4 * (int)id.x + b, 4 * (int)id.y + a)];
    precise float m = s / 16.0f;
    Ao[id.xy] = m;
}
// R7b-5 (P452): GaCodesIn: Ao (H x W, float codes) = Su[clamp(y + SY), clamp(x + SX)] >> 6 (a codes << 6 crop; SY SX = 0 or the integer
// seed: the reference's seeded neighbour N(clamp(y + sy), clamp(x + sx)) with the clamp at the crop's own edge).
Texture2D<uint> Su : register(t3);
[numthreads(8, 8, 1)] void GaCodesIn(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    float2 sd = SeedYX(); int y = clamp((int)id.y + (int)sd.x, 0, (int)H - 1), x = clamp((int)id.x + (int)sd.y, 0, (int)W - 1);
#ifdef GA_NV12
    Ao[id.xy] = (float)(Su[int2(x + (int)OX, y + (int)OY)] << 2);   // P515: 8-bit luma (the meter's CPU conversion: u << 2)
#else
    Ao[id.xy] = (float)(Su[int2(x + (int)OX, y + (int)OY)] >> 6);   // P515: OY OX = the tile's origin in the stacked capture (0 for the =2 crop)
#endif
}
)HLSL";

// R7b-5e-1 (P470): GPU port of PcSeedFromMeans in double (own cbuffer and registers, separate from kHlslAlign): PcMean, PcPrep (Hann from a CPU
// double table), PcFft (one group per line, CPU twiddles from the Fft1 recurrence), PcCross (|c| = float sqrt start + Newton in double), PcArg
// (first max, top-two gap) -> Sd {sy, sx, gap}. Needs doubles + ExtendedDoublesShaderInstructions; otherwise the CPU path below. Not wired yet.
inline const char* kHlslPhaseCorr = R"HLSL(
cbuffer C : register(b0) { uint N; uint INV; uint COL; uint BASE; };
#ifdef PC_TEX   // R7b-5e-2a (P474): inputs straight from the GaQuarterMean R32_FLOAT textures (N x N); otherwise structured buffers
Texture2D<float> Qa : register(t0);
Texture2D<float> Qb : register(t1);
float Q(uint k, uint i) { int3 p = int3(i % N, i / N, 0); return k == 0 ? Qa.Load(p) : Qb.Load(p); }
#else
StructuredBuffer<float> Qa : register(t0);
StructuredBuffer<float> Qb : register(t1);
float Q(uint k, uint i) { return k == 0 ? Qa[i] : Qb[i]; }
#endif
StructuredBuffer<uint4> Win : register(t2);   // .xy = wy[i], .zw = wx[i]
StructuredBuffer<uint4> Tw  : register(t3);   // twiddles, forward (N-1) then inverse (N-1); .xy re .zw im
RWStructuredBuffer<uint4> B  : register(u0);   // complex doubles: [0, N*N) = F(a), [N*N, 2N*N) = F(b), [2N*N, 3N*N) = X
RWStructuredBuffer<uint2> Mn : register(u1);   // means (2)
RWStructuredBuffer<uint4> Sd : register(u2);   // seed {sy, sx, gap lo, gap hi}
double D(uint2 v) { return asdouble(v.x, v.y); }
uint2 U(double d) { uint lo, hi; asuint(d, lo, hi); return uint2(lo, hi); }
double2 LdC(uint i) { uint4 v = B[i]; return double2(asdouble(v.x, v.y), asdouble(v.z, v.w)); }
void StC(uint i, double2 c) { B[i] = uint4(U(c.x), U(c.y)); }
groupshared double gs[128];
groupshared double gr[128], gi[128];
groupshared double pb1[128], pb2[128]; groupshared uint pbi[128];
// (1) mean: thread t sums row t in order (double), then thread 0 sums the row sums in order. Group id x = input k.
[numthreads(128, 1, 1)] void PcMean(uint3 g : SV_GroupID, uint t : SV_GroupIndex)
{
    precise double s = 0.0; for (uint x = 0; x < N; ++x) s = s + (double)Q(g.x, t * N + x);
    gs[t] = s; GroupMemoryBarrierWithGroupSync();
    if (t == 0) { precise double m = 0.0; for (uint y = 0; y < N; ++y) m = m + gs[y]; m = m / (double)(N * N); Mn[g.x] = U(m); }
}
// (2) minus mean x Hann; dispatch (N*N/64, 2)
[numthreads(64, 1, 1)] void PcPrep(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x, k = id.y, y = i / N, x = i % N; uint4 w = Win[y], w2 = Win[x];
    precise double wv = D(w.xy) * D(w2.zw); precise double v = ((double)Q(k, i) - D(Mn[k])) * wv;
    StC(k * N * N + i, double2(v, 0.0));
}
// (3,4,6) 1D FFT of one line per group (N = 128, 64 threads), as Fft1: bit reverse, stages with the CPU twiddle table, x 1/N if inverse.
uint Rev(uint i) { return reversebits(i) >> (32 - firstbithigh(N)); }
[numthreads(64, 1, 1)] void PcFft(uint3 g : SV_GroupID, uint t : SV_GroupIndex)
{
    uint base = BASE + g.y * N * N, L = g.x;
    for (uint r = 0; r < 2; ++r) { uint p = t + r * 64; uint e = COL ? p * N + L : L * N + p; double2 c = LdC(base + e); uint q = Rev(p); gr[q] = c.x; gi[q] = c.y; }
    GroupMemoryBarrierWithGroupSync();
    for (uint len = 2; len <= N; len <<= 1) {
        uint h = len >> 1, i = (t / h) * len, k = t % h; uint4 w = Tw[INV * (N - 1) + h - 1 + k];
        precise double wr = asdouble(w.x, w.y), wi = asdouble(w.z, w.w);
        precise double ur = gr[i + k], ui = gi[i + k], ar = gr[i + k + h], ai = gi[i + k + h];
        precise double vr = ar * wr - ai * wi; precise double vi = ar * wi + ai * wr;
        GroupMemoryBarrierWithGroupSync();
        gr[i + k] = ur + vr; gi[i + k] = ui + vi; gr[i + k + h] = ur - vr; gi[i + k + h] = ui - vi;
        GroupMemoryBarrierWithGroupSync();
    }
    precise double sc = 1.0 / (double)N;
    for (uint r2 = 0; r2 < 2; ++r2) { uint p = t + r2 * 64; uint e = COL ? p * N + L : L * N + p; precise double xr = gr[p], xi = gi[p];
        if (INV) { xr = xr * sc; xi = xi * sc; } StC(base + e, double2(xr, xi)); }
}
// (5) cross power F(b) conj(F(a)) / (|c| + 1e-9); |c| = float sqrt + 2 Newton steps in double (SM5 has no double sqrt)
[numthreads(64, 1, 1)] void PcCross(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x; double2 a = LdC(i), b = LdC(N * N + i);
    precise double cr = b.x * a.x - b.y * (-a.y); precise double ci = b.x * (-a.y) + b.y * a.x;
    precise double m2 = cr * cr + ci * ci; precise double ms = m2; precise double f = 1.0;
    [loop] for (uint it = 0; it < 12 && ms > 0.0 && ms < 1e-30; ++it) { ms = ms * 1.2676506002282294e30; f = f * 8.8817841970012523e-16; }   // x 2^100, root x 2^-50
    [loop] for (uint it2 = 0; it2 < 12 && ms > 1e30; ++it2) { ms = ms * 7.8886090522101181e-31; f = f * 1125899906842624.0; }
    precise double s = (double)sqrt((float)ms) * f;   // float start (SM5 has no double sqrt), kept in float range by power-of-2 scaling
    if (m2 > 0.0) { s = 0.5 * (s + m2 / s); s = 0.5 * (s + m2 / s); s = 0.5 * (s + m2 / s); } else s = 0.0;
    precise double dn = s + 1e-9; StC(2 * N * N + i, double2(cr / dn, ci / dn));
}
// (7) argmax (first maximum, top-two gap) over the real part: thread t scans row t in order, thread 0 merges rows in order.
[numthreads(128, 1, 1)] void PcArg(uint t : SV_GroupIndex)
{
    double b1 = -1e300, b2 = -1e300; uint bi = 0;
    for (uint x = 0; x < N; ++x) { uint i = t * N + x; double v = LdC(2 * N * N + i).x; if (v > b1) { b2 = b1; b1 = v; bi = i; } else if (v > b2) b2 = v; }
    pb1[t] = b1; pb2[t] = b2; pbi[t] = bi; GroupMemoryBarrierWithGroupSync();
    if (t == 0) { double c1 = -1e300, c2 = -1e300; uint ci = 0;
        for (uint y = 0; y < N; ++y) { if (pb1[y] > c1) { c2 = max(c1, pb2[y]); c1 = pb1[y]; ci = pbi[y]; } else c2 = max(c2, pb1[y]); }
        int iy = (int)(ci / N), ix = (int)(ci % N); int n2 = (int)N / 2; int dy = iy < n2 ? iy : iy - (int)N, dx = ix < n2 ? ix : ix - (int)N;
        precise double gp = c1 - c2; Sd[0] = uint4(asuint(4 * dy), asuint(4 * dx), U(gp)); }
}
// P641g TEST ONLY (CUT=g ring stage): sub-pixel refinement of the PcArg peak: 3-point parabola per axis on the real part of X around the peak (wrapped),
// offset clamped to [-0.5, 0.5] (0 if the peak is not a strict local maximum); Sf = float4(4 (dy + fy), 4 (dx + fx), 0, 0) in full-res px. Sd unchanged.
RWStructuredBuffer<float4> Sf : register(u3);
float PcV(int y, int x) { int n = (int)N; uint i = (uint)(((y % n) + n) % n) * N + (uint)(((x % n) + n) % n); return (float)LdC(2 * N * N + i).x; }
float PcPara(float a, float b, float c) { float d = a - 2.0f * b + c; return d < 0.0f ? clamp(0.5f * (a - c) / d, -0.5f, 0.5f) : 0.0f; }
[numthreads(1, 1, 1)] void PcSub(uint t : SV_GroupIndex)
{
    int dy = asint(Sd[0].x) / 4, dx = asint(Sd[0].y) / 4; float v0 = PcV(dy, dx);
    float fy = PcPara(PcV(dy - 1, dx), v0, PcV(dy + 1, dx)), fx = PcPara(PcV(dy, dx - 1), v0, PcV(dy, dx + 1));
    Sf[0] = float4(4.0f * ((float)dy + fy), 4.0f * ((float)dx + fx), 0.0f, 0.0f);
}
)HLSL";

// R7b-4 (P449), CPU seed fallback (a 128x128 complex FFT does not fit groupshared in one group): the reference's phasecorr on the
// read-back GaQuarterMean output qa (Gt) and qb (neighbour), qh x qw (powers of 2), in double: minus mean, Hann window, normalised
// cross power F(b) conj(F(a)) / (|.| + 1e-9), inverse, first maximum, gap = top-two peak gap, shift x4. Returns the seed (sy, sx).
namespace pcdetail {
inline void Fft1(std::vector<std::complex<double>>& a, bool inv)
{
    size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) { size_t bit = n >> 1; for (; j & bit; bit >>= 1) j ^= bit; j ^= bit; if (i < j) std::swap(a[i], a[j]); }
    for (size_t len = 2; len <= n; len <<= 1) { double ang = 2 * 3.14159265358979323846 / double(len) * (inv ? 1 : -1); std::complex<double> wl(std::cos(ang), std::sin(ang));
        for (size_t i = 0; i < n; i += len) { std::complex<double> w(1); for (size_t k = 0; k < len / 2; ++k) { auto u = a[i + k], v = a[i + k + len / 2] * w; a[i + k] = u + v; a[i + k + len / 2] = u - v; w *= wl; } } }
    if (inv) for (auto& x : a) x /= double(n);
}
inline void Fft2(std::vector<std::complex<double>>& a, int h, int w, bool inv)
{
    std::vector<std::complex<double>> r(w), c(h);
    for (int y = 0; y < h; ++y) { for (int x = 0; x < w; ++x) r[x] = a[(size_t)y * w + x]; Fft1(r, inv); for (int x = 0; x < w; ++x) a[(size_t)y * w + x] = r[x]; }
    for (int x = 0; x < w; ++x) { for (int y = 0; y < h; ++y) c[y] = a[(size_t)y * w + x]; Fft1(c, inv); for (int y = 0; y < h; ++y) a[(size_t)y * w + x] = c[y]; }
}
} // namespace pcdetail
inline void PcSeedFromMeans(const float* qa, const float* qb, int qh, int qw, int& sy, int& sx, double* gap = nullptr)
{
    std::vector<double> wy(qh), wx(qw); for (int i = 0; i < qh; ++i) wy[i] = 0.5 - 0.5 * std::cos(2 * 3.14159265358979323846 * i / (qh - 1));
    for (int i = 0; i < qw; ++i) wx[i] = 0.5 - 0.5 * std::cos(2 * 3.14159265358979323846 * i / (qw - 1));
    const float* Z[2] = {qa, qb}; std::vector<std::complex<double>> F[2]; size_t n = (size_t)qh * qw;
    for (int k = 0; k < 2; ++k) { double m = 0; for (size_t i = 0; i < n; ++i) m += (double)Z[k][i]; m /= double(n); F[k].resize(n);
        for (int y = 0; y < qh; ++y) for (int x = 0; x < qw; ++x) F[k][(size_t)y * qw + x] = ((double)Z[k][(size_t)y * qw + x] - m) * (wy[y] * wx[x]);
        pcdetail::Fft2(F[k], qh, qw, false); }
    std::vector<std::complex<double>> X(n);
    for (size_t i = 0; i < n; ++i) { auto c = F[1][i] * std::conj(F[0][i]); X[i] = c / (std::abs(c) + 1e-9); }
    pcdetail::Fft2(X, qh, qw, true); size_t bi = 0; double b1 = -1e300, b2 = -1e300;
    for (size_t i = 0; i < n; ++i) { double v = X[i].real(); if (v > b1) { b2 = b1; b1 = v; bi = i; } else if (v > b2) b2 = v; }
    if (gap) *gap = b1 - b2;
    int iy = int(bi / qw), ix = int(bi % qw); int dy = iy < qh / 2 ? iy : iy - qh, dx = ix < qw / 2 ? ix : ix - qw; sy = 4 * dy; sx = 4 * dx;
}

// R7b-5e-1b (P472): CPU tables for kHlslPhaseCorr (square n x n, n a power of two). win: 2 doubles per index (wy, wx), the same Hann as
// PcSeedFromMeans; tw: 2*(n-1) complex doubles (re, im), forward block then inverse block, built with the Fft1 recurrence (w *= wl) so the
// GPU butterflies use bit-identical twiddles. Upload win as n x 16-byte and tw as 2*(n-1) x 16-byte structured elements.
inline void PcPhaseCorrTables(int n, std::vector<double>& win, std::vector<double>& tw)
{
    win.assign(2 * (size_t)n, 0.0);
    for (int i = 0; i < n; ++i) { double w = 0.5 - 0.5 * std::cos(2 * 3.14159265358979323846 * i / (n - 1)); win[2 * (size_t)i] = w; win[2 * (size_t)i + 1] = w; }
    tw.assign(4 * (size_t)(n - 1), 0.0);
    for (int inv = 0; inv < 2; ++inv) for (int len = 2; len <= n; len <<= 1) { double ang = 2 * 3.14159265358979323846 / double(len) * (inv ? 1 : -1);
        std::complex<double> wl(std::cos(ang), std::sin(ang)), w(1);
        for (int k = 0; k < len / 2; ++k) { size_t j = (size_t)inv * (n - 1) + len / 2 - 1 + k; tw[2 * j] = w.real(); tw[2 * j + 1] = w.imag(); w *= wl; } }
}

// P712g (R7a, TEST ONLY behind PUSHMPC_TEST_GRAIN_METER_C=1): meter (c) on the remover's flows, the block table on the GPU.
// The order of grain_meter.h frontRest / meter_c.front: Avg = ((G + W0) + W1) / 3 (float; /3 as double * third, rounded to float);
// gauss2 = horizontal then vertical float conv (o = o + k[i] * a, index clamp, taps from the host = GaussTaps); P = hpf(W - G);
// per block of the 16-tile grid (EV 96, B 16: 400 blocks a tile) one thread, row-major: the two largest gx^2 + gy^2 (double np.gradient of
// gauss2(Avg, 1.5); the host takes hypot), sums of P0 * P1, e2 (float gradient energy of gauss2(Avg, 2)), G, the 4 flow components (double).
// Record = 11 doubles (uint2 each): gx1 gy1 gx2 gy2 sp se sl f0y f0x f1y f1x. Own string and cbuffer (kHlsl untouched).
struct McConsts { float KT[16][4]; uint32_t W, H, NT, R; uint32_t TH[2], pad0, pad1; uint32_t TO[16][4]; };
inline const char* kHlslMc = R"HLSL(
cbuffer MC : register(b0) { float4 KT[16]; uint W, H, NT, R; uint TH0, TH1, mp0, mp1; uint4 TO[16]; };
Texture2D<uint>   Gt : register(t0);
#ifdef GM_NV12
float Cd(int2 p) { return (float)(Gt[p] << 2); }
#else
float Cd(int2 p) { return (float)(Gt[p] >> 6); }
#endif
Texture2D<float>  I1 : register(t1);
Texture2D<float>  I2 : register(t2);
Texture2D<float2> FA : register(t3);
Texture2D<float2> FB : register(t4);
Texture2D<float>  I5 : register(t5);
Texture2D<float>  I6 : register(t6);
RWTexture2D<float> O0 : register(u0);
RWTexture2D<float> O1 : register(u1);
RWTexture2D<float> O2 : register(u2);
RWStructuredBuffer<uint2> Rec : register(u3);
// Avg (u0), D0 = W0 - G (u1), D1 = W1 - G (u2); I1 = W0, I2 = W1
[numthreads(8, 8, 1)] void McAvg(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    float g = Cd(int2(id.xy)); float w0 = I1[id.xy]; float w1 = I2[id.xy];
    precise float s0 = g + w0; precise float s = s0 + w1;
    precise double q = (double)s * asdouble(TH0, TH1);
    O0[id.xy] = (float)q;
    precise float d0 = w0 - g; precise float d1 = w1 - g; O1[id.xy] = d0; O2[id.xy] = d1;
}
// gauss2 halves: I5 in, u0 out; NT taps, radius R
[numthreads(8, 8, 1)] void McGH(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    precise float o = 0.0f;
    for (uint i = 0; i < NT; ++i) { int x = clamp((int)id.x + (int)i - (int)R, 0, (int)W - 1); precise float m = KT[i].x * I5[int2(x, id.y)]; o = o + m; }
    O0[id.xy] = o;
}
[numthreads(8, 8, 1)] void McGV(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    precise float o = 0.0f;
    for (uint i = 0; i < NT; ++i) { int y = clamp((int)id.y + (int)i - (int)R, 0, (int)H - 1); precise float m = KT[i].x * I5[int2(id.x, y)]; o = o + m; }
    O0[id.xy] = o;
}
// hpf: u0 = I5 - I6 (D - gauss2(D, 2))
[numthreads(8, 8, 1)] void McHp(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    precise float p = I5[id.xy] - I6[id.xy]; O0[id.xy] = p;
}
// one thread per block: I1 = P0, I2 = P1, FA / FB = flows (.x dy, .y dx), I5 = gauss2(Avg, 1.5), I6 = gauss2(Avg, 2)
[numthreads(64, 1, 1)] void McBlock(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= 6400u) return;
    uint j = id.x / 400u, b = id.x % 400u; int y0 = (int)TO[j].y + 96 + 16 * (int)(b / 20u), x0 = (int)TO[j].x + 96 + 16 * (int)(b % 20u);
    double b1 = -1.0, b2 = -1.0, gx1 = 0.0, gy1 = 0.0, gx2 = 0.0, gy2 = 0.0;
    precise double sp = 0.0, se = 0.0, sl = 0.0, m0 = 0.0, m1 = 0.0, m2 = 0.0, m3 = 0.0;
    for (int y = y0; y < y0 + 16; ++y) for (int x = x0; x < x0 + 16; ++x) {
        precise double dy = (double)I5[int2(x, y + 1)] - (double)I5[int2(x, y - 1)]; precise double gy = dy * 0.5;
        precise double dx = (double)I5[int2(x + 1, y)] - (double)I5[int2(x - 1, y)]; precise double gx = dx * 0.5;
        precise double qx = gx * gx; precise double qy = gy * gy; precise double m = qx + qy;
        if (m > b1) { b2 = b1; gx2 = gx1; gy2 = gy1; b1 = m; gx1 = gx; gy1 = gy; } else if (m > b2) { b2 = m; gx2 = gx; gy2 = gy; }
        precise float ey = I6[int2(x, y + 1)] - I6[int2(x, y - 1)]; precise float ty = ey * 0.5f;
        precise float ex = I6[int2(x + 1, y)] - I6[int2(x - 1, y)]; precise float tx = ex * 0.5f;
        precise float py = ty * ty; precise float px = tx * tx; precise float e2 = py + px;
        precise double pp = (double)I1[int2(x, y)] * (double)I2[int2(x, y)];
        sp = sp + pp; se = se + (double)e2; sl = sl + (double)Cd(int2(x, y));
        float2 a = FA[int2(x, y)], c = FB[int2(x, y)];
        m0 = m0 + (double)a.x; m1 = m1 + (double)a.y; m2 = m2 + (double)c.x; m3 = m3 + (double)c.y;
    }
    uint o = id.x * 11u; uint lo, hi;
    asuint(gx1, lo, hi); Rec[o + 0] = uint2(lo, hi); asuint(gy1, lo, hi); Rec[o + 1] = uint2(lo, hi);
    asuint(gx2, lo, hi); Rec[o + 2] = uint2(lo, hi); asuint(gy2, lo, hi); Rec[o + 3] = uint2(lo, hi);
    asuint(sp, lo, hi); Rec[o + 4] = uint2(lo, hi); asuint(se, lo, hi); Rec[o + 5] = uint2(lo, hi); asuint(sl, lo, hi); Rec[o + 6] = uint2(lo, hi);
    asuint(m0, lo, hi); Rec[o + 7] = uint2(lo, hi); asuint(m1, lo, hi); Rec[o + 8] = uint2(lo, hi);
    asuint(m2, lo, hi); Rec[o + 9] = uint2(lo, hi); asuint(m3, lo, hi); Rec[o + 10] = uint2(lo, hi);
}
// P790g TEST ONLY (PUSHMPC_TEST_GRAIN_METER_C_TILES=1): the per-tile path on a 2048x2048 atlas of 16 cells of 512 (cell = tile, the capture
// stage's own layout). Gt = the stacked capture stage (3 slots of 2048 rows); mp0 = the source slot's first row.
// McGcT: Gu = the centre slot as codes (uint copy; P010 -> uint has no CopySubresourceRegion). McWarpT: GmWarp's math (Keys a = -0.5,
// coordinate clamp then tap clamp) with both clamps at the 512 cell edge (each tile on its own, as meter (a)'s frontUnit); FA = the flows atlas.
RWTexture2D<uint> Gu : register(u4);
[numthreads(8, 8, 1)] void McGcT(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    Gu[id.xy] = Gt[int2(id.x, id.y + mp0)];
}
float KeysT(float t)
{
    t = abs(t); precise float t2 = t * t; precise float t3 = t2 * t;
    if (t <= 1.0f) { precise float v = (1.5f * t3 - 2.5f * t2) + 1.0f; return v; }
    if (t < 2.0f) { precise float v = ((-0.5f * t3 + 2.5f * t2) - 4.0f * t) + 2.0f; return v; }
    return 0.0f;
}
[numthreads(8, 8, 1)] void McWarpT(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    int cx = (int)(id.x & ~511u), cy = (int)(id.y & ~511u); int ly = (int)id.y - cy, lx = (int)id.x - cx;
    float2 f = FA[id.xy];
    precise float sy = (float)ly + f.x; precise float sx = (float)lx + f.y;
    sy = clamp(sy, 0.0f, 511.0f); sx = clamp(sx, 0.0f, 511.0f);
    float fy = floor(sy), fx = floor(sx); int y0 = (int)fy, x0 = (int)fx; precise float ty = sy - fy; precise float tx = sx - fx;
    float wy[4], wx[4];
    [unroll] for (int k = 0; k < 4; ++k) { wy[k] = KeysT(ty - (float)(k - 1)); wx[k] = KeysT(tx - (float)(k - 1)); }
    precise float o = 0.0f;
    [unroll] for (int i = 0; i < 4; ++i) { int yy = (int)mp0 + cy + clamp(y0 + i - 1, 0, 511); precise float a = 0.0f;
        [unroll] for (int j = 0; j < 4; ++j) { precise float m = wx[j] * Cd(int2(cx + clamp(x0 + j - 1, 0, 511), yy)); a = a + m; }
        precise float mo = wy[i] * a; o = o + mo; }
    O0[id.xy] = o;
}
)HLSL";

} // namespace pushmpc::grainmerge
