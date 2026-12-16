// The grain merge's constants and CPU twins (P393; the stage: engine/src/stages/grain.h, the shaders: shaders/grain_*.hlsl).
// GPU compose + residual-weighted 3-frame merge on P010 luma (R16_UINT views, 10-bit codes << 6), a port of the offline
// reference's compose()/wmerge().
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


// P528: GmCut / GmV2 cut constants (cbuffer row CA, CD, CN, CK): a block is active iff a block mean > kCutAct; changed iff |mean(Gt) - mean(Wk)| > kCutDiff;
// a centre is a cut vs Wk iff kCutNum * changed > kCutDen * active (0.30 as an exact integer ratio). The host read-back uses the same values.
inline constexpr float kCutAct = 72.0f, kCutDiff = 16.0f; inline constexpr unsigned kCutNum = 10, kCutDen = 3;
inline bool CutTrip(unsigned active, unsigned changed) { return active && 1ull * kCutNum * changed > 1ull * kCutDen * active; }
// Constant buffer layout (matches cbuffer GM in shaders/grain_merge.hlsl). 16-byte rows.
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
// The merge strength (GrainStrength x the published level, on the WHOLE sD; MakeConsts derives sD^2, sD^2/2, 3 sD and sD from it) is
// pm::grain::MergeStrength (logic/picture/grain.h); levelOut / Levels() stay the measured level (logs, tables, restore-grain).

// Four compute passes (shaders/grain_merge.hlsl), 8x8 groups, one entry point each:
//  GmH1: T1 = horizontal sigma-1 of (Gt, W0 - Gt, W1 - Gt)          (Gt/W0/W1: R16_UINT, code = v >> 6)
//  GmV1: T2 = vertical sigma-1 of T1 -> (g, r0, r1)
//  GmH2: T3 = horizontal sigma-2 of (r0^2, r1^2)
//  GmV2: e = vertical sigma-2 of T3; band, weights, merge; Out = clamp(round(out), 0, 1023) << 6
//  GmWarp (R7b): Wo = warp_bic(Ns, Fl); with GM_WSF the passes above take Wo-style float W0/W1.
//  P566 (N6): with GM_NV12 the textures are NV12 luma (R8_UINT, 8-bit codes): Cd() = code << 2 (10-bit units, so bands, cut constants and sD
//  stay as they are); GmV2 Out = clamp(round((o / d) * 0.25), 0, 255); passthrough = the raw 8-bit code. Without GM_NV12 the P010 text is unchanged.

// R7b-2 (P438): one search level of the reference block-match align (REG16, S 8) as separate compute passes (own cbuffer,
// shaders/grain_align.hlsl). Float images (R32_FLOAT), tile grid NY x NX = (H/8 - 1) x (W/8 - 1), candidate field R32G32_FLOAT (.x dy, .y dx).
//  GaGaussH / GaGaussV: gauss2 sigma 1 (clamp-to-edge, a = a + k*v in tap order); GaBmean: 2x2 box mean (((a+b)+c)+d)/4, out dims in H, W.
//  GaWarpBil: Ao = warp_bil(Bn, pix(Pc)) (bilinear field from tile centres i*8 + 7.5, coordinate clamp, x0/y0 <= W-2/H-2).
//  GaBlockS: Bq[q][by][bx] = sum over the 8x8 block of (A - Bn(shifted by offset q, clamped))^2, float, y outer / x inner.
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
//  GaBlockS + GaPick with R 1, lam 0 (PEN 1e-3), BIAS 1.0, DOPARA 1, CI 0, Pc = the current field: Best .yz = (F + d) + para.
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

// R7b-5e-1 (P470): the reference's phasecorr on the GaQuarterMean output in double (own cbuffer and registers, shaders/grain_seed.hlsl): PcMean, PcPrep (Hann from a CPU
// double table), PcFft (one group per line, CPU twiddles from the Fft1 recurrence), PcCross (|c| = float sqrt start + Newton in double), PcArg
// (first max, top-two gap) -> Sd {sy, sx, gap}. Needs doubles + ExtendedDoublesShaderInstructions; without them the merge runs unaligned.

// R7b-5e-1b (P472): CPU tables for shaders/grain_seed.hlsl (square n x n, n a power of two). win: 2 doubles per index (wy, wx), the reference's
// Hann; tw: 2*(n-1) complex doubles (re, im), forward block then inverse block, built with the reference FFT's recurrence (w *= wl) so the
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


} // namespace pushmpc::grainmerge
