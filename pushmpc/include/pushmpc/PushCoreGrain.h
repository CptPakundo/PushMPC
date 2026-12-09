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
inline bool AllZero(const double sD[6]) { for (int b = 0; b < 6; ++b) if (sD[b] != 0) return false; return true; }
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

// R7b-5e-1 (P470): GPU port of PcSeedFromMeans in double (own cbuffer and registers, shaders/grain_seed.hlsl): PcMean, PcPrep (Hann from a CPU
// double table), PcFft (one group per line, CPU twiddles from the Fft1 recurrence), PcCross (|c| = float sqrt start + Newton in double), PcArg
// (first max, top-two gap) -> Sd {sy, sx, gap}. Needs doubles + ExtendedDoublesShaderInstructions; otherwise the CPU path below. Not wired yet.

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

// R7b-5e-1b (P472): CPU tables for shaders/grain_seed.hlsl (square n x n, n a power of two). win: 2 doubles per index (wy, wx), the same Hann as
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
// Record = 11 doubles (uint2 each): gx1 gy1 gx2 gy2 sp se sl f0y f0x f1y f1x. shaders/grain_meter.hlsl.
struct McConsts { float KT[16][4]; uint32_t W, H, NT, R; uint32_t TH[2], pad0, pad1; uint32_t TO[16][4]; };

} // namespace pushmpc::grainmerge
