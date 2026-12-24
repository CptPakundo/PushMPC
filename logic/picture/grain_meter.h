// logic/picture/grain_meter.h: the grain meter's maths. Pure: no thread, no clock, no <format>, no system call but the question which vectors the
// processor has (tests/contract/grain.cpp refuses to compile when a thread or <format> comes in). Who feeds it: engines/grain/.
// ref::      the back end (motion gate, rule G3, luma bands, rule A, cluster bootstrap, sparse-band inheritance, clip state) and
// ref::fe::  its pixel front end (phasecorr seed, REG16 align RF 8, warp_bic, flat mask, per-block pb / fm / ge / lvl), lifted verbatim from the
//            offline reference grain_meter_ref.cpp at 12d2aae (track grain/meter-tool), where they were checked against the Python reference
//            (P365: every band's state exact, levels within 1.8e-7).
#pragma once
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>
#include <map>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>
#include "../../base/exact_float.h"
#include "grain.h"         // NpSum: the float taps' sum, one copy
#include "grain_tiles.h"   // Pow2Crop, SdLabel
#if defined(_M_X64) || defined(__x86_64__) || defined(_M_IX86) || defined(__i386__)
#define PUSHMPC_GM_X86 1
#include <immintrin.h>
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#define PUSHMPC_GM_AVX2_FN
#else
#define PUSHMPC_GM_AVX2_FN __attribute__((target("avx2")))
#endif
#endif

PM_EXACT_FLOAT_BEGIN   // fused multiply-adds would change the bits on ARM

namespace pushmpc::grainmeter {
constexpr double kKhp = 0.93534696102142334;   // the HP filter's gain (x - gauss2(x, 2) on white noise), P357 khp.txt
}
namespace pushmpc::grainmeter::ref {
constexpr int NB = 6;
constexpr double E[NB + 1] = {64, 192, 320, 448, 576, 704, 940.01};
inline constexpr const char* NAMES[NB] = {"64-192", "192-320", "320-448", "448-576", "576-704", "704-940"};
constexpr int R = 4000;
constexpr uint64_t SEED = 3450;
constexpr double FLOOR = 1.5;
constexpr float kFlatMotion = 0.20f, kStillMotion = 0.10f;   // the motion gate: a block's motion measure up to which it counts / counts whatever its gradient
constexpr double kMaxGradient = 17.0;                        // rule G3: and with a gradient up to this
constexpr double kCiLo = 2.5, kCiHi = 97.5;                  // percentiles of the bootstrap: the 95 % interval

// what a flat block's two differences share at one place, and 1 and 2 places apart across and down (likesOf): the sums the scene's coarseness is made of
struct Likes { double same = 0, across1 = 0, across2 = 0, down1 = 0, down2 = 0;
               Likes& operator+=(const Likes& o) { same += o.same; across1 += o.across1; across2 += o.across2; down1 += o.down1; down2 += o.down2; return *this; } };
struct Block { double pb; float fm; double ge, lvl; int64_t t, j; Likes likes = {}; };
struct Band {
    int n = 0, nTrip = 0, nTiles5 = 0; bool decidable = false;
    double sigma = NAN, ciLo = NAN, ciHi = NAN, level = 0, levelOut = 0, nanShare = 0;
    std::string state, stateOut;
};
// likes: how coarse the grain is, of 1: how alike its samples 1 and 2 apart are, across and down (same = 1; all 0: nothing to tell from)
struct Result { Band b[NB]; std::string clip; int gated = 0, ruleDrops = 0, clippedLo = 0, clippedHi = 0; Likes likes; };

// rule A: a band can be decided with enough blocks in enough tiles, from kRuleTrips triplets; with fewer triplets it can still speak for its shot
constexpr int kRuleTrips = 3, kRuleBlocks = 20, kRuleTiles = 2, kTileBlocks = 5;   // a tile counts from kTileBlocks blocks of the band on
inline bool speaks(const Band& e) { return e.n >= kRuleBlocks && e.nTiles5 >= kRuleTiles; }

inline double ss(double c, double khp) { return (c > 0 ? 1.0 : (c < 0 ? -1.0 : 0.0)) * std::sqrt(std::fabs(c) / khp); }

inline int bandOf(double lvl)   // numpy: clip(searchsorted(E, lvl, 'right') - 1, 0, NB - 1)
{
    int i = int(std::upper_bound(E, E + NB + 1, lvl) - E) - 1;
    return std::clamp(i, 0, NB - 1);
}

inline double pct(std::vector<double> v, double q)   // numpy linear percentile, NaN ignored
{
    v.erase(std::remove_if(v.begin(), v.end(), [](double x) { return std::isnan(x); }), v.end());
    if (v.empty()) return NAN;
    std::sort(v.begin(), v.end());
    double pos = q / 100.0 * double(v.size() - 1); size_t lo = size_t(std::floor(pos)); size_t hi = std::min(lo + 1, v.size() - 1);
    return v[lo] + (pos - double(lo)) * (v[hi] - v[lo]);
}

inline Result meter(const std::vector<Block>& all, double khp, bool g3)
{
    Result res;
    std::vector<Block> D; std::set<int64_t> tiles;
    for (const Block& b : all) {
        bool keepRule = !g3 || (b.ge <= kMaxGradient || b.fm <= kStillMotion);
        if (b.fm <= kFlatMotion) { ++res.gated; if (!keepRule) ++res.ruleDrops; }
        if (keepRule) { D.push_back(b); tiles.insert(b.j); }
    }
    std::vector<const Block*> k; std::map<int64_t, int> ci;
    for (const Block& b : D) if (b.fm <= kFlatMotion) { k.push_back(&b); ci.emplace(b.t * 100 + b.j, 0); }
    int nc = 0; for (auto& kv : ci) kv.second = nc++;
    Likes sum; for (const Block* b : k) sum += b->likes;
    if (sum.same > 0) res.likes = {1, sum.across1 / sum.same, sum.across2 / sum.same, sum.down1 / sum.same, sum.down2 / sum.same};
    std::vector<double> Sp(size_t(nc) * NB, 0.0), Sn(size_t(nc) * NB, 0.0);
    std::vector<int> bi(k.size());
    for (size_t i = 0; i < k.size(); ++i) {
        if (k[i]->lvl < E[0]) ++res.clippedLo;
        if (k[i]->lvl >= E[NB]) ++res.clippedHi;
        bi[i] = bandOf(k[i]->lvl); int c = ci[k[i]->t * 100 + k[i]->j];
        Sp[size_t(c) * NB + bi[i]] += k[i]->pb; Sn[size_t(c) * NB + bi[i]] += 1.0;
    }
    std::vector<std::vector<double>> bs(NB, std::vector<double>(R, NAN));
    if (nc > 0) {
        std::mt19937_64 rng(SEED); std::uniform_int_distribution<int> u(0, nc - 1); std::vector<double> w(nc);
        for (int r = 0; r < R; ++r) {
            std::fill(w.begin(), w.end(), 0.0);
            for (int q = 0; q < nc; ++q) w[u(rng)] += 1.0;
            for (int m = 0; m < NB; ++m) {
                double a = 0, d = 0;
                for (int c = 0; c < nc; ++c) { a += w[c] * Sp[size_t(c) * NB + m]; d += w[c] * Sn[size_t(c) * NB + m]; }
                bs[m][r] = d > 0 ? ss(a / d, khp) : NAN;
            }
        }
    }
    for (int m = 0; m < NB; ++m) {
        Band& e = res.b[m]; std::set<int64_t> trips; std::map<int64_t, int> tc; double sum = 0;
        for (size_t i = 0; i < k.size(); ++i) if (bi[i] == m) { ++e.n; trips.insert(k[i]->t); ++tc[k[i]->j]; sum += k[i]->pb; }
        e.nTrip = int(trips.size());
        for (int64_t q : tiles) if (tc[q] >= kTileBlocks) ++e.nTiles5;
        e.decidable = speaks(e) && e.nTrip >= kRuleTrips;
        if (e.n) {
            e.sigma = ss(sum / e.n, khp); e.ciLo = pct(bs[m], kCiLo); e.ciHi = pct(bs[m], kCiHi);
            e.nanShare = double(std::count_if(bs[m].begin(), bs[m].end(), [](double x) { return std::isnan(x); })) / R;
        }
        if (e.decidable) { e.state = e.ciLo > FLOOR ? "grain" : (e.ciHi < FLOOR ? "clean" : "abstain"); e.level = e.state == "grain" ? e.sigma : 0.0; }
    }
    std::vector<int> dec; for (int m = 0; m < NB; ++m) if (res.b[m].decidable) dec.push_back(m);
    for (int m = 0; m < NB; ++m) {
        Band& e = res.b[m];
        if (e.decidable) { e.stateOut = e.state; e.levelOut = e.level; continue; }
        if (dec.empty()) { e.stateOut = "abstain"; e.levelOut = 0; continue; }
        int d = 1 << 30; for (int x : dec) d = std::min(d, std::abs(x - m));
        int pick = -1; for (int x : dec) if (std::abs(x - m) == d && (pick < 0 || res.b[x].level < res.b[pick].level)) pick = x;
        e.stateOut = res.b[pick].state + "(from " + NAMES[pick] + ")"; e.levelOut = res.b[pick].level;
    }
    bool anyGrain = false, allClean = !dec.empty();
    for (int m : dec) { anyGrain |= res.b[m].state == "grain"; allClean &= res.b[m].state == "clean"; }
    res.clip = dec.empty() ? "abstain" : (anyGrain ? "grain" : (allClean ? "clean" : "abstain"));
    return res;
}

}   // namespace pushmpc::grainmeter::ref

namespace pushmpc::grainmeter::ref::fe {
constexpr double kPi = 3.14159265358979323846, kLowest = -1e300;   // kLowest: under every value there is
constexpr int kRim = 96, kBlock = 16;                              // the flat blocks: kBlock x kBlock, kRim off the edges
constexpr double kFlatPct = 40, kEdgeSigma = 1.5, kZeroBias = 0.98;   // the flat share of the blocks (percentile of their edges); the edges' blur; the search's bias to its start
struct Img { int H = 0, W = 0; std::vector<float> v; float at(int y, int x) const { return v[(size_t)y * W + x]; } };
struct Fld { int ny = 0, nx = 0; std::vector<float> v; float& at(int y, int x, int c) { return v[((size_t)y * nx + x) * 2 + c]; }
             float at(int y, int x, int c) const { return v[((size_t)y * nx + x) * 2 + c]; } };
inline int clampi(int a, int lo, int hi) { return a < lo ? lo : (a > hi ? hi : a); }
inline Img gauss2(const Img& f, double sg)
{
    constexpr int kReach = 3;   // sigmas
    int r = (int)(kReach * sg + 0.5), n = 2 * r + 1; std::vector<double> kd(n);
    for (int i = 0; i < n; ++i) { double x = (i - r) / sg; kd[i] = std::exp(-0.5 * (x * x)); }
    double s = pm::grain::NpSum(kd.data(), n);
    std::vector<float> k(n); for (int i = 0; i < n; ++i) k[i] = (float)(kd[i] / s);
    // tap by tap over a whole row: each sample adds up its taps in their order, so the bits are those of the plain loop, and a compiler can make vectors of it
    int H = f.H, W = f.W; std::vector<float> h((size_t)H * W, 0.0f), wide((size_t)W + 2 * r); Img o{H, W, std::vector<float>((size_t)H * W, 0.0f)};
    auto add = [W](float* to, const float* from, float by) { for (int x = 0; x < W; ++x) to[x] = to[x] + by * from[x]; };
    for (int y = 0; y < H; ++y) { for (int x = 0; x < W + 2 * r; ++x) wide[x] = f.at(y, clampi(x - r, 0, W - 1));
        for (int i = 0; i < n; ++i) add(&h[(size_t)y * W], &wide[i], k[i]); }
    for (int y = 0; y < H; ++y) for (int i = 0; i < n; ++i) add(&o.v[(size_t)y * W], &h[(size_t)clampi(y + i - r, 0, H - 1) * W], k[i]);
    return o;
}
inline Img bmean2(const Img& a)
{
    Img o{a.H / 2, a.W / 2, {}}; o.v.resize((size_t)o.H * o.W);
    for (int y = 0; y < o.H; ++y) for (int x = 0; x < o.W; ++x)
        o.v[(size_t)y * o.W + x] = (((a.at(2 * y, 2 * x) + a.at(2 * y, 2 * x + 1)) + a.at(2 * y + 1, 2 * x)) + a.at(2 * y + 1, 2 * x + 1)) / 4.0f;
    return o;
}
inline Fld interp(const Fld& F, const std::vector<float>& ys, const std::vector<float>& xs, int S)
{
    float c0 = (float)(S - 0.5), Sf = (float)S; Fld o{(int)ys.size(), (int)xs.size(), {}}; o.v.resize((size_t)o.ny * o.nx * 2);
    std::vector<int> y0(o.ny), y1(o.ny), x0(o.nx), x1(o.nx); std::vector<float> ay(o.ny), ax(o.nx);
    for (int i = 0; i < o.ny; ++i) { float cy = (ys[i] - c0) / Sf; y0[i] = clampi((int)std::floor(cy), 0, F.ny - 1); y1[i] = clampi(y0[i] + 1, 0, F.ny - 1);
        double t = (double)cy - y0[i]; ay[i] = (float)(t < 0 ? 0 : (t > 1 ? 1 : t)); }
    for (int i = 0; i < o.nx; ++i) { float cx = (xs[i] - c0) / Sf; x0[i] = clampi((int)std::floor(cx), 0, F.nx - 1); x1[i] = clampi(x0[i] + 1, 0, F.nx - 1);
        double t = (double)cx - x0[i]; ax[i] = (float)(t < 0 ? 0 : (t > 1 ? 1 : t)); }
    for (int i = 0; i < o.ny; ++i) for (int j = 0; j < o.nx;) {   // the places between the same two columns share what the rows give
        const float a = ay[i], ma = 1.0f - a; int end = j + 1; while (end < o.nx && x0[end] == x0[j] && x1[end] == x1[j]) ++end;
        float left0[2], left1[2], right0[2], right1[2];
        for (int c = 0; c < 2; ++c) { left0[c] = F.at(y0[i], x0[j], c) * ma; left1[c] = F.at(y1[i], x0[j], c) * a; right0[c] = F.at(y0[i], x1[j], c) * ma; right1[c] = F.at(y1[i], x1[j], c) * a; }
        for (float* to = &o.at(i, j, 0); j < end; ++j, to += 2) { const float b = ax[j], mb = 1.0f - b; for (int c = 0; c < 2; ++c) to[c] = ((left0[c] * mb + left1[c] * mb) + right0[c] * b) + right1[c] * b; } }
    return o;
}
inline Fld pix(const Fld& F, int H, int W, int S)
{
    std::vector<float> ys(H), xs(W); for (int i = 0; i < H; ++i) ys[i] = (float)i; for (int i = 0; i < W; ++i) xs[i] = (float)i; return interp(F, ys, xs, S);
}
inline std::vector<double> warp_bil(const Img& im, const Fld& pf)
{
    int H = im.H, W = im.W; std::vector<double> o((size_t)H * W);
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
        float sy = (float)y + pf.at(y, x, 0), sx = (float)x + pf.at(y, x, 1);
        sy = sy < 0 ? 0.0f : (sy > H - 1 ? (float)(H - 1) : sy); sx = sx < 0 ? 0.0f : (sx > W - 1 ? (float)(W - 1) : sx);
        int y0 = std::min((int)sy, H - 2), x0 = std::min((int)sx, W - 2); double ay = (double)sy - y0, ax = (double)sx - x0;
        o[(size_t)y * W + x] = (((double)im.at(y0, x0) * (1 - ay) * (1 - ax) + (double)im.at(y0 + 1, x0) * ay * (1 - ax)) + (double)im.at(y0, x0 + 1) * (1 - ay) * ax) + (double)im.at(y0 + 1, x0 + 1) * ay * ax; }
    return o;
}
inline float keys(double t, double a = -0.5)
{
    constexpr int k3 = 3, k5 = 5;   // of the cubic itself
    t = std::fabs(t); double t2 = t * t, t3 = t2 * t;
    return (float)(t <= 1 ? ((a + 2) * t3 - (a + k3) * t2) + 1 : (t < 2 ? ((a * t3 - (k5 * a) * t2) + (8 * a) * t) - 4 * a : 0.0));
}
inline Img warp_bic(const Img& im, const std::vector<float>& vy, const std::vector<float>& vx)
{
    int H = im.H, W = im.W; Img o{H, W, std::vector<float>((size_t)H * W)};
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
        size_t p = (size_t)y * W + x; float sy = (float)y + vy[p], sx = (float)x + vx[p];
        sy = sy < 0 ? 0.0f : (sy > H - 1 ? (float)(H - 1) : sy); sx = sx < 0 ? 0.0f : (sx > W - 1 ? (float)(W - 1) : sx);
        int y0 = (int)sy, x0 = (int)sx; double ty = (double)sy - y0, tx = (double)sx - x0; float wy[4], wx[4];   // neither is below 0: cut off is rounded down
        for (int k = 0; k < 4; ++k) { wy[k] = keys(ty - (k - 1)); wx[k] = keys(tx - (k - 1)); }
        float out = 0.0f;
        if (y0 >= 1 && x0 >= 1 && y0 < H - 2 && x0 < W - 2) {
            for (int i = 0; i < 4; ++i) { const float* r = &im.v[(size_t)(y0 + i - 1) * W + x0 - 1]; out = out + wy[i] * ((((0.0f + wx[0] * r[0]) + wx[1] * r[1]) + wx[2] * r[2]) + wx[3] * r[3]); }
            o.v[p] = out; continue; }
        for (int i = 0; i < 4; ++i) { int yy = clampi(y0 + i - 1, 0, H - 1); float acc = 0.0f;
            for (int j = 0; j < 4; ++j) acc = acc + wx[j] * im.at(yy, clampi(x0 + j - 1, 0, W - 1)); out = out + wy[i] * acc; }
        o.v[p] = out; }
    return o;
}
struct Srch { Fld d; std::vector<float> C; int R = 0, ny = 0, nx = 0; std::vector<int> jy, jx; std::vector<float> bc, sc; std::vector<uint8_t> edge; };
// Wn is double (warp_bil levels: numpy cost in float64) or float (warp_bic refine: numpy cost in float32); block sums in double either way.
template <class T> Srch search(const Img& Lt, const std::vector<T>& Wn, int R, int S, double lam, double bias)
{
    int H = Lt.H, W = Lt.W, by = H / S, bx = W / S; Srch s; s.R = R; s.ny = by - 1; s.nx = bx - 1; int n = 2 * R + 1, nt = s.ny * s.nx;
    s.C.assign((size_t)n * n * nt, 0.0f); std::vector<double> b((size_t)by * bx); double npx = (double)(2 * S) * (2 * S);
    for (int iy = 0; iy < n; ++iy) for (int ix = 0; ix < n; ++ix) { int dy = iy - R, dx = ix - R; std::fill(b.begin(), b.end(), 0.0);
        for (int y = 0; y < by * S; ++y) { int yy = clampi(y + dy, 0, H - 1);
            for (int x = 0; x < bx * S; ++x) { T dd = (T)Lt.at(y, x) - Wn[(size_t)yy * W + clampi(x + dx, 0, W - 1)]; T q = dd * dd; b[(size_t)(y / S) * bx + x / S] += (double)q; } }
        double pen = (1e-3 + lam * npx) * (dy * dy + dx * dx);
        for (int ty = 0; ty < s.ny; ++ty) for (int tx = 0; tx < s.nx; ++tx) {
            T b00 = (T)b[(size_t)ty * bx + tx], b10 = (T)b[(size_t)(ty + 1) * bx + tx], b01 = (T)b[(size_t)ty * bx + tx + 1], b11 = (T)b[(size_t)(ty + 1) * bx + tx + 1];
            T c = ((b00 + b10) + b01) + b11; float v = (float)(c + (T)pen);
            if (iy == R && ix == R) v = v * (float)bias;
            s.C[((size_t)iy * n + ix) * nt + (size_t)ty * s.nx + tx] = v; } }
    s.d = Fld{s.ny, s.nx, std::vector<float>((size_t)nt * 2)}; s.jy.resize(nt); s.jx.resize(nt); s.bc.resize(nt); s.sc.resize(nt); s.edge.resize(nt);
    for (int t = 0; t < nt; ++t) { int k = 0; float bv = s.C[t]; for (int q = 1; q < n * n; ++q) if (s.C[(size_t)q * nt + t] < bv) { bv = s.C[(size_t)q * nt + t]; k = q; }
        float sv = INFINITY; for (int q = 0; q < n * n; ++q) if (q != k && s.C[(size_t)q * nt + t] < sv) sv = s.C[(size_t)q * nt + t];
        s.jy[t] = k / n; s.jx[t] = k % n; s.bc[t] = bv; s.sc[t] = sv; s.edge[t] = s.jy[t] == 0 || s.jy[t] == 2 * R || s.jx[t] == 0 || s.jx[t] == 2 * R;
        s.d.v[2 * t] = (float)(s.jy[t] - R); s.d.v[2 * t + 1] = (float)(s.jx[t] - R); }
    return s;
}
// P432 (P425 F + FD): the fast search. Block sums of squared differences in fp32, side by side over adjacent dx; the 2x2 tile sum and penalty in
// double as before. act (optional): only tiles with act[t] are searched (the caller fills the others). Accepted vs the verbatim search by the
// ruling of 12-05 17:40: band table exact, levels <= 0.01, block-bar misses only from float-level cost ties.
// Three ways to the same bits, since each lane adds in the verbatim order (a contract row compares them): AVX2 and SSE2 on x86, and Plain, written so
// that any compiler can make vectors of it (NEON on ARM). BestLanes is the one place that chooses.
enum class Lanes { Plain, Sse2, Avx2 };
#if defined(PUSHMPC_GM_X86)
// what the processor says of itself (eax, ebx, ecx, edx), and which registers the system saves. Not the compiler's own question: it needs a library that zig does not bring
#if defined(_MSC_VER) && !defined(__clang__)
inline void CpuId(int (&r)[4], int leaf) { __cpuidex(r, leaf, 0); }
inline uint32_t SavedState() { return uint32_t(_xgetbv(0)); }
#else
inline void CpuId(int (&r)[4], int leaf) { __asm__ volatile("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(leaf), "c"(0)); }
inline uint32_t SavedState() { uint32_t low, high; __asm__ volatile("xgetbv" : "=a"(low), "=d"(high) : "c"(0)); return low; }
#endif
#endif
inline Lanes BestLanes()
{
#if defined(PUSHMPC_GM_X86)
    static const bool avx2 = [] {
        // Intel SDM: CPUID leaf 07H = structured extended features (EBX bit 5 AVX2); XCR0 bits 1|2 = SSE + AVX state the OS saves
        constexpr int kLeafExt = 7, kXcr0SseAvx = 6;
        int r[4]; CpuId(r, 0); if (r[0] < kLeafExt) return false; CpuId(r, 1); if (!(r[2] & (1 << 27)) || !(r[2] & (1 << 28))) return false;
        if ((SavedState() & kXcr0SseAvx) != kXcr0SseAvx) return false; CpuId(r, kLeafExt); return (r[1] & (1 << 5)) != 0;
    }();
    return avx2 ? Lanes::Avx2 : Lanes::Sse2;
#else
    return Lanes::Plain;
#endif
}
inline const char* FastPathName() { constexpr const char* kNames[] = {"fast plain", "fast SSE2", "fast AVX2"}; return kNames[int(BestLanes())]; }
// one S x S block of L (W x H) against one row of n offsets (dy; dx from 0 on) in wp (WP wide): the sum of offset ix goes to out[ix * stride]
struct BlockRow { const float* wp; size_t WP; const float* L; int W, H, S, n, bY, bX, dy; float* out; size_t stride;
                  const float* Left(int yy) const { return L + (size_t)(bY * S + yy) * W + bX * S; }
                  const float* Right(int yy, int ix) const { return wp + (size_t)clampi(bY * S + yy + dy, 0, H - 1) * WP + bX * S + ix; } };
template <int N> int bsPlain(const BlockRow& b, int ix)
{
    for (; ix + N <= b.n; ix += N) { float acc[N] = {};
        for (int yy = 0; yy < b.S; ++yy) { const float* lr = b.Left(yy); const float* wr = b.Right(yy, ix);
            for (int xx = 0; xx < b.S; ++xx) for (int k = 0; k < N; ++k) { const float d = lr[xx] - wr[xx + k]; acc[k] = acc[k] + d * d; } }
        for (int k = 0; k < N; ++k) b.out[(size_t)(ix + k) * b.stride] = acc[k]; }
    return ix;
}
#if defined(PUSHMPC_GM_X86)
PUSHMPC_GM_AVX2_FN inline int bsAvx2(const BlockRow& b, int ix)
{
    constexpr int kSide = 3;   // so many vectors at once: one alone would wait for its own sum at every step
    while (b.n >= 8 && ix < b.n) { int at[kSide], m = 0; for (; m < kSide && ix < b.n; ++m, ix += 8) at[m] = std::min(ix, b.n - 8);   // the last ones may lie over those before: the same sums again
        __m256 acc[kSide] = {_mm256_setzero_ps(), _mm256_setzero_ps(), _mm256_setzero_ps()}; for (int k = m; k < kSide; ++k) at[k] = at[0];
        for (int yy = 0; yy < b.S; ++yy) { const float *lr = b.Left(yy), *w0 = b.Right(yy, at[0]), *w1 = b.Right(yy, at[1]), *w2 = b.Right(yy, at[2]);
            for (int xx = 0; xx < b.S; ++xx) { const __m256 l = _mm256_set1_ps(lr[xx]); const __m256 d0 = _mm256_sub_ps(l, _mm256_loadu_ps(w0 + xx)), d1 = _mm256_sub_ps(l, _mm256_loadu_ps(w1 + xx)), d2 = _mm256_sub_ps(l, _mm256_loadu_ps(w2 + xx));
                acc[0] = _mm256_add_ps(acc[0], _mm256_mul_ps(d0, d0)); acc[1] = _mm256_add_ps(acc[1], _mm256_mul_ps(d1, d1)); acc[2] = _mm256_add_ps(acc[2], _mm256_mul_ps(d2, d2)); } }
        alignas(32) float o[8]; for (int q = 0; q < m; ++q) { _mm256_store_ps(o, acc[q]); for (int k = 0; k < 8; ++k) b.out[(size_t)(at[q] + k) * b.stride] = o[k]; } }
    return std::min(ix, b.n);
}
inline int bsSse2(const BlockRow& b, int ix)
{
    for (; ix + 4 <= b.n; ix += 4) { __m128 acc = _mm_setzero_ps();
        for (int yy = 0; yy < b.S; ++yy) { const float* lr = b.Left(yy); const float* wr = b.Right(yy, ix);
            for (int xx = 0; xx < b.S; ++xx) { __m128 d = _mm_sub_ps(_mm_set1_ps(lr[xx]), _mm_loadu_ps(wr + xx)); acc = _mm_add_ps(acc, _mm_mul_ps(d, d)); } }
        alignas(16) float o[4]; _mm_store_ps(o, acc); for (int k = 0; k < 4; ++k) b.out[(size_t)(ix + k) * b.stride] = o[k]; }
    return ix;
}
#endif
inline void blockSums(const BlockRow& b, Lanes way)
{
    int ix = 0;
#if defined(PUSHMPC_GM_X86)
    if (way == Lanes::Avx2) ix = bsAvx2(b, ix);
    if (way != Lanes::Plain) ix = bsSse2(b, ix);
#endif
    if (way == Lanes::Plain) ix = bsPlain<4>(b, ix);
    bsPlain<1>(b, ix);   // the offsets that fill no vector
}
template <class T> Srch searchF(const Img& Lt, const std::vector<T>& Wn, int R, int S, double lam, double bias, const std::vector<uint8_t>* act)
{
    int H = Lt.H, W = Lt.W, by = H / S, bx = W / S; Srch s; s.R = R; s.ny = by - 1; s.nx = bx - 1; int n = 2 * R + 1, nt = s.ny * s.nx, nb = by * bx;
    int WP = W + 2 * R; std::vector<float> wp((size_t)H * WP);
    for (int y = 0; y < H; ++y) for (int i = 0; i < WP; ++i) wp[(size_t)y * WP + i] = (float)Wn[(size_t)y * W + clampi(i - R, 0, W - 1)];
    std::vector<uint8_t> need(nb, act ? 0 : 1);
    if (act) for (int t = 0; t < nt; ++t) if ((*act)[t]) { int ty = t / s.nx, tx = t % s.nx; need[ty * bx + tx] = need[(ty + 1) * bx + tx] = need[ty * bx + tx + 1] = need[(ty + 1) * bx + tx + 1] = 1; }
    std::vector<float> bs((size_t)n * n * nb, 0.0f); const Lanes way = BestLanes();
    for (int iy = 0; iy < n; ++iy) for (int b = 0; b < nb; ++b)
        if (need[b]) blockSums({wp.data(), (size_t)WP, Lt.v.data(), W, H, S, n, b / bx, b % bx, iy - R, bs.data() + (size_t)iy * n * nb + b, (size_t)nb}, way);
    double npx = (double)(2 * S) * (2 * S); s.C.assign((size_t)n * n * nt, 0.0f);
    for (int q = 0; q < n * n; ++q) { int dy = q / n - R, dx = q % n - R; double pen = (1e-3 + lam * npx) * (dy * dy + dx * dx); const float* B = bs.data() + (size_t)q * nb;
        for (int t = 0; t < nt; ++t) { if (act && !(*act)[t]) continue; int ty = t / s.nx, tx = t % s.nx;
            double c = (((double)B[ty * bx + tx] + (double)B[(ty + 1) * bx + tx]) + (double)B[ty * bx + tx + 1]) + (double)B[(ty + 1) * bx + tx + 1];
            float v = (float)(c + pen); if (q == R * n + R) v = v * (float)bias; s.C[(size_t)q * nt + t] = v; } }
    s.d = Fld{s.ny, s.nx, std::vector<float>((size_t)nt * 2, 0.0f)}; s.jy.assign(nt, R); s.jx.assign(nt, R); s.bc.assign(nt, INFINITY); s.sc.assign(nt, INFINITY); s.edge.assign(nt, 0);
    std::vector<float> best(s.C.begin(), s.C.begin() + nt), second(nt, INFINITY); std::vector<int> pick(nt, 0);   // the first of the lowest, and the lowest of the others: offset by offset, as they lie in memory
    for (int q = 1; q < n * n; ++q) { const float* c = &s.C[(size_t)q * nt]; float *b1 = best.data(), *b2 = second.data(); int* at = pick.data();
        for (int t = 0; t < nt; ++t) { const float v = c[t], b = b1[t], o = b2[t]; const bool less = v < b; b2[t] = less ? b : v < o ? v : o; b1[t] = less ? v : b; at[t] = less ? q : at[t]; } }
    for (int t = 0; t < nt; ++t) { if (act && !(*act)[t]) continue;
        const int k = pick[t]; s.jy[t] = k / n; s.jx[t] = k % n; s.bc[t] = best[t]; s.sc[t] = second[t]; s.edge[t] = s.jy[t] == 0 || s.jy[t] == 2 * R || s.jx[t] == 0 || s.jx[t] == 2 * R;
        s.d.v[2 * t] = (float)(s.jy[t] - R); s.d.v[2 * t + 1] = (float)(s.jx[t] - R); }
    return s;
}
// FD dedupe (P425 prereg: radius 2 tiles): a candidate's tile whose 5x5 window of the candidate field equals an earlier candidate's
// bitwise has the same costs, so its search is skipped and its results copied (P425 S3: exact on 64/64 units)
inline bool winEq(const Fld& A, const Fld& B, int ty, int tx)
{
    for (int i = std::max(0, ty - 2); i <= std::min(A.ny - 1, ty + 2); ++i) for (int j = std::max(0, tx - 2); j <= std::min(A.nx - 1, tx + 2); ++j)
        if (std::memcmp(&A.v[((size_t)i * A.nx + j) * 2], &B.v[((size_t)i * B.nx + j) * 2], 2 * sizeof(float))) return false;
    return true;
}
inline Fld para(const Srch& s)
{
    int n = 2 * s.R, m = n + 1, nt = s.ny * s.nx; Fld o{s.ny, s.nx, std::vector<float>((size_t)nt * 2, 0.0f)};
    auto C = [&](int a, int b, int t) { return s.C[((size_t)a * m + b) * nt + t]; };
    for (int t = 0; t < nt; ++t) { int jy = s.jy[t], jx = s.jx[t], jyc = clampi(jy, 1, n - 1), jxc = clampi(jx, 1, n - 1); float c = C(jyc, jxc, t);
        auto f = [&](float mm, float pp) { float den = (mm - 2.0f * c) + pp; if (!(den > 1.0f && c > 0)) return 0.0f;
            float r = 0.5f * (mm - pp) / std::max(den, 1e-9f); return r < -0.5f ? -0.5f : (r > 0.5f ? 0.5f : r); };
        o.v[2 * t] = (jy > 0 && jy < n) ? f(C(jyc - 1, jxc, t), C(jyc + 1, jxc, t)) : 0.0f;
        o.v[2 * t + 1] = (jx > 0 && jx < n) ? f(C(jyc, jxc - 1, t), C(jyc, jxc + 1, t)) : 0.0f; }
    return o;
}
inline Fld med3(const Fld& F)
{
    Fld o{F.ny, F.nx, std::vector<float>(F.v.size())}; constexpr int kWin = 9; float w[kWin];
    for (int y = 0; y < F.ny; ++y) for (int x = 0; x < F.nx; ++x) for (int c = 0; c < 2; ++c) { int q = 0;
        for (int a = -1; a <= 1; ++a) for (int b = -1; b <= 1; ++b) w[q++] = F.at(clampi(y + a, 0, F.ny - 1), clampi(x + b, 0, F.nx - 1), c);
        std::nth_element(w, w + kWin / 2, w + kWin); o.at(y, x, c) = w[kWin / 2]; }
    return o;
}
inline float medianf(std::vector<float> v)
{
    size_t n = v.size(); std::sort(v.begin(), v.end()); return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0f;
}
struct Rec { int ny, nx, R; std::vector<int> k; std::vector<float> bc, sc; };
constexpr int kMeterRC = 8, kMeterRF = 8, kRemoverRC = 8, kRemoverRF = 4;   // search radii (coarsest / finer levels) per path
// p127.align(Gt, Nb, 8) with the phasecorr seed taken as input (shift_int applied). RC: search radius at the coarsest level,
// RF: at the finer levels (meter 8 = p127.align; remover 4 = the m0 defaults the remover was tuned with, P356/P360/P364; ruling P379).
inline std::pair<std::vector<float>, std::vector<float>> align(const Img& Yt, const Img& Yn0, int sy0, int sx0, int RC, int RF, std::vector<Rec>& rec, std::vector<double>* edgeShare = nullptr, bool fast = false)
{
    const int S = 8, LEVELS = 4; const double lam = 1.0, c0 = S - 0.5; Img Yn = Yn0;
    for (int y = 0; y < Yn.H; ++y) for (int x = 0; x < Yn.W; ++x) Yn.v[(size_t)y * Yn.W + x] = Yn0.at(clampi(y + sy0, 0, Yn.H - 1), clampi(x + sx0, 0, Yn.W - 1));
    std::vector<Img> Lt{gauss2(Yt, 1.0)}, Ln{gauss2(Yn, 1.0)};
    for (int l = 1; l < LEVELS; ++l) { Lt.push_back(bmean2(gauss2(Lt.back(), 1.0))); Ln.push_back(bmean2(gauss2(Ln.back(), 1.0))); }
    auto log = [&](const Srch& s) { Rec r{s.ny, s.nx, s.R, {}, s.bc, s.sc}; r.k.resize(s.jy.size()); for (size_t t = 0; t < s.jy.size(); ++t) r.k[t] = s.jy[t] * (2 * s.R + 1) + s.jx[t]; rec.push_back(r); };
    Fld F; bool have = false;
    for (int l = LEVELS - 1; l >= 0; --l) {
        int H = Lt[l].H, W = Lt[l].W, nty = H / S - 1, ntx = W / S - 1; std::vector<Fld> cands; int R; double lm;
        if (!have) { cands.push_back(Fld{nty, ntx, std::vector<float>((size_t)nty * ntx * 2, 0.0f)}); R = RC; lm = 0.0; }
        else {
            std::vector<float> ys(nty), xs(ntx); for (int i = 0; i < nty; ++i) ys[i] = (float)((i * S + c0 - 0.5) / 2); for (int i = 0; i < ntx; ++i) xs[i] = (float)((i * S + c0 - 0.5) / 2);
            Fld a = interp(F, ys, xs, S); for (auto& v : a.v) v = 2 * v; cands.push_back(a); R = RF; lm = lam;
            Fld b{nty, ntx, std::vector<float>((size_t)nty * ntx * 2)}; float c0f = (float)c0, Sf = (float)S;
            for (int i = 0; i < nty; ++i) for (int j = 0; j < ntx; ++j) { int iy = clampi((int)std::nearbyint((ys[i] - c0f) / Sf), 0, F.ny - 1), ix = clampi((int)std::nearbyint((xs[j] - c0f) / Sf), 0, F.nx - 1);
                for (int c = 0; c < 2; ++c) b.at(i, j, c) = 2 * F.at(iy, ix, c); }
            cands.push_back(b);
            std::vector<float> m0v, m1v; for (int t = 0; t < F.ny * F.nx; ++t) { m0v.push_back(F.v[2 * t]); m1v.push_back(F.v[2 * t + 1]); }
            float md[2] = {2 * medianf(m0v), 2 * medianf(m1v)}; Fld g{nty, ntx, std::vector<float>((size_t)nty * ntx * 2)};
            for (int t = 0; t < nty * ntx; ++t) { g.v[2 * t] = md[0]; g.v[2 * t + 1] = md[1]; } cands.push_back(g);
        }
        Fld bestF; std::vector<float> bestc; std::vector<uint8_t> bestE; std::vector<Srch> done; const int nt = nty * ntx;
        for (size_t c = 0; c < cands.size(); ++c) { const Fld& P = cands[c];
            std::vector<uint8_t> act; std::vector<int> from; const bool dd = fast && c > 0;
            if (dd) { act.assign(nt, 1); from.assign(nt, -1);
                for (int t = 0; t < nt; ++t) for (size_t c2 = 0; c2 < c; ++c2) if (winEq(cands[c2], P, t / ntx, t % ntx)) { act[t] = 0; from[t] = (int)c2; break; } }
            Fld pf = pix(P, H, W, S); std::vector<double> Wn = warp_bil(Ln[l], pf);
            Srch s = fast ? searchF(Lt[l], Wn, R, S, lm, kZeroBias, dd ? &act : nullptr) : search(Lt[l], Wn, R, S, lm, kZeroBias);
            if (dd) for (int t = 0; t < nt; ++t) if (!act[t]) { const Srch& o = done[from[t]];   // skipped: the earlier candidate's results (same costs)
                s.jy[t] = o.jy[t]; s.jx[t] = o.jx[t]; s.bc[t] = o.bc[t]; s.sc[t] = o.sc[t]; s.edge[t] = o.edge[t]; s.d.v[2 * t] = o.d.v[2 * t]; s.d.v[2 * t + 1] = o.d.v[2 * t + 1]; }
            log(s);
            Fld Fc = P; for (size_t i = 0; i < Fc.v.size(); ++i) Fc.v[i] = P.v[i] + s.d.v[i];
            if (l == 0) { Fld p = para(s); for (size_t i = 0; i < Fc.v.size(); ++i) Fc.v[i] = Fc.v[i] + p.v[i]; }
            if (bestc.empty()) { bestc = s.bc; bestF = Fc; bestE = s.edge; }
            else for (size_t t = 0; t < bestc.size(); ++t) if ((!dd || act[t]) && s.bc[t] < bestc[t]) { bestc[t] = s.bc[t]; bestF.v[2 * t] = Fc.v[2 * t]; bestF.v[2 * t + 1] = Fc.v[2 * t + 1]; bestE[t] = s.edge[t]; }
            if (fast && c + 1 < cands.size()) { s.C.clear(); s.C.shrink_to_fit(); done.push_back(std::move(s)); }
        }
        if (edgeShare) {   // m0b.edge_active(st, S, (0, h, 0, w), margin 32): % of edge-hit tiles whose centre lies 32 px inside the tile
            double sc = double(1 << l), hit = 0, cnt = 0;
            for (int i = 0; i < nty; ++i) for (int j = 0; j < ntx; ++j) { double cy = (i * S + S - 0.5) * sc, cx = (j * S + S - 0.5) * sc;
                if (cy >= 32 && cy < Yt.H - 32 && cx >= 32 && cx < Yt.W - 32) { cnt += 1; hit += bestE[(size_t)i * ntx + j]; } }
            edgeShare->push_back(cnt > 0 ? 100.0 * hit / cnt : NAN); }
        F = med3(bestF); have = true;
    }
    for (int it = 0; it < 2; ++it) {
        int H = Lt[0].H, W = Lt[0].W; Fld pf = pix(F, H, W, S); std::vector<float> vy((size_t)H * W), vx((size_t)H * W);
        for (size_t i = 0; i < vy.size(); ++i) { vy[i] = pf.v[2 * i]; vx[i] = pf.v[2 * i + 1]; }
        Img Wn = warp_bic(Ln[0], vy, vx); Srch s = fast ? searchF(Lt[0], Wn.v, 1, S, 0.0, 1.0, nullptr) : search(Lt[0], Wn.v, 1, S, 0.0, 1.0); log(s); Fld p = para(s);
        for (size_t i = 0; i < F.v.size(); ++i) F.v[i] = (F.v[i] + s.d.v[i]) + p.v[i];
    }
    Fld pf = pix(F, Yt.H, Yt.W, S); std::vector<float> fy((size_t)Yt.H * Yt.W), fx(fy.size());
    for (size_t i = 0; i < fy.size(); ++i) { fy[i] = pf.v[2 * i] + (float)sy0; fx[i] = pf.v[2 * i + 1] + (float)sx0; }
    return {fy, fx};
}
// ---- Pixel front end, part 2: phasecorr seed, sobel / flat mask, hp, per-block pb / fm / ge / lvl (p354 native + stat, p359 ge / lvl).
inline void fft1(std::vector<std::complex<double>>& a, bool inv)   // iterative radix-2, n a power of 2
{
    size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) { size_t bit = n >> 1; for (; j & bit; bit >>= 1) j ^= bit; j ^= bit; if (i < j) std::swap(a[i], a[j]); }
    for (size_t len = 2; len <= n; len <<= 1) { double ang = 2 * kPi / double(len) * (inv ? 1 : -1); std::complex<double> wl(std::cos(ang), std::sin(ang));
        for (size_t i = 0; i < n; i += len) { std::complex<double> w(1); for (size_t k = 0; k < len / 2; ++k) { auto u = a[i + k], v = a[i + k + len / 2] * w; a[i + k] = u + v; a[i + k + len / 2] = u - v; w *= wl; } } }
    if (inv) for (auto& x : a) x /= double(n);
}
inline void fft2(std::vector<std::complex<double>>& a, int h, int w, bool inv)
{
    std::vector<std::complex<double>> r(w), c(h);
    for (int y = 0; y < h; ++y) { for (int x = 0; x < w; ++x) r[x] = a[(size_t)y * w + x]; fft1(r, inv); for (int x = 0; x < w; ++x) a[(size_t)y * w + x] = r[x]; }
    for (int x = 0; x < w; ++x) { for (int y = 0; y < h; ++y) c[y] = a[(size_t)y * w + x]; fft1(c, inv); for (int y = 0; y < h; ++y) a[(size_t)y * w + x] = c[y]; }
}
// m0c.phasecorr(A, B): 4x4 means, minus mean, Hann window, normalised cross power, integer argmax (first max), x4. gap = top-two peak gap.
inline std::pair<int, int> phasecorr(const Img& A, const Img& Bm, double* gap = nullptr)
{
    int h = A.H / 4 * 4, w = A.W / 4 * 4, qh = h / 4, qw = w / 4; std::vector<std::complex<double>> F[2];
    std::vector<double> wy(qh), wx(qw); for (int i = 0; i < qh; ++i) wy[i] = 0.5 - 0.5 * std::cos(2 * kPi * i / (qh - 1));
    for (int i = 0; i < qw; ++i) wx[i] = 0.5 - 0.5 * std::cos(2 * kPi * i / (qw - 1));
    const Img* Z[2] = {&A, &Bm};
    for (int k = 0; k < 2; ++k) { std::vector<double> q((size_t)qh * qw); double m = 0;
        for (int y = 0; y < qh; ++y) for (int x = 0; x < qw; ++x) { double s = 0; for (int a = 0; a < 4; ++a) for (int b = 0; b < 4; ++b) s += Z[k]->at(4 * y + a, 4 * x + b);
            q[(size_t)y * qw + x] = (double)(float)(s / 16.0); m += q[(size_t)y * qw + x]; }
        m /= double(q.size()); F[k].resize(q.size());
        for (int y = 0; y < qh; ++y) for (int x = 0; x < qw; ++x) F[k][(size_t)y * qw + x] = (q[(size_t)y * qw + x] - m) * (wy[y] * wx[x]);
        fft2(F[k], qh, qw, false); }
    std::vector<std::complex<double>> X(F[0].size());
    for (size_t i = 0; i < X.size(); ++i) { auto c = F[1][i] * std::conj(F[0][i]); X[i] = c / (std::abs(c) + 1e-9); }
    fft2(X, qh, qw, true); size_t bi = 0; double b1 = kLowest, b2 = kLowest;
    for (size_t i = 0; i < X.size(); ++i) { double v = X[i].real(); if (v > b1) { b2 = b1; b1 = v; bi = i; } else if (v > b2) b2 = v; }
    if (gap) *gap = b1 - b2;
    int iy = int(bi / qw), ix = int(bi % qw); int dy = iy < qh / 2 ? iy : iy - qh, dx = ix < qw / 2 ? ix : ix - qw; return {4 * dy, 4 * dx};
}
// P810g (grain SD path R1; NOTHING calls it yet): the SD seed of s784.py (s775.seed_fix): phasecorr on the centred power-of-two crop of the
// active picture, then a cost check on the quarter-mean grid overlap: candidates {seed, (0,0)}; (0,0) only when its mean squared difference
// is strictly lower (ties and an empty overlap keep the seed). cost = s775.cost: quarter means (4x4, as phasecorr: double sum, then float),
// the neighbour shifted by shift_int (edge clamp), margin max(|s|) // 4 + 1 quarter pixels per candidate, float difference squared in double,
// numpy pairwise mean. The tile path keeps plain phasecorr (its seeds feed the 4K / 1080p fnv gates).
inline double nppairwise(const double* a, size_t n)   // numpy pairwise_sum (float64, contiguous): blocks of <= 128 as NpSum, halves split at a multiple of 8
{
    if (n <= 128) return pm::grain::NpSum(a, int(n));
    size_t n2 = n / 2; n2 -= n2 % 8; return nppairwise(a, n2) + nppairwise(a + n2, n - n2);
}
inline std::vector<float> sdQmean(const Img& Z, int sy, int sx)   // quarter means of Z shifted by (sy, sx) with edge clamp (m0c.shift_int)
{
    const int qh = Z.H / 4, qw = Z.W / 4; std::vector<float> q((size_t)qh * qw);
    for (int y = 0; y < qh; ++y) for (int x = 0; x < qw; ++x) { double s = 0;
        for (int a = 0; a < 4; ++a) for (int b = 0; b < 4; ++b) s += Z.at(clampi(4 * y + a + sy, 0, Z.H - 1), clampi(4 * x + b + sx, 0, Z.W - 1));
        q[(size_t)y * qw + x] = (float)(s / 16.0); }
    return q;
}
inline double sdSeedCost(const Img& A, const Img& Bm, int sy, int sx)
{
    const int qh = A.H / 4, qw = A.W / 4, m = std::max(std::abs(sy), std::abs(sx)) / 4 + 1;
    if (qh - 2 * m <= 0 || qw - 2 * m <= 0) return NAN;   // numpy: the mean of an empty overlap is nan (never lower)
    const std::vector<float> qa = sdQmean(A, 0, 0), qb = sdQmean(Bm, sy, sx); std::vector<double> d;
    d.reserve((size_t)(qh - 2 * m) * (qw - 2 * m));
    for (int y = m; y < qh - m; ++y) for (int x = m; x < qw - m; ++x) { const double v = (double)(float)(qa[(size_t)y * qw + x] - qb[(size_t)y * qw + x]); d.push_back(v * v); }
    return nppairwise(d.data(), d.size()) / double(d.size());
}
struct SdSeedOut { int s[2] = {}; bool fallback = false; int raw[2] = {}; double gap = 0; };
inline SdSeedOut SdSeed(const Img& A, const Img& Bm)
{
    const Crop c = Pow2Crop(A.W, A.H); Img ca{c.h, c.w, std::vector<float>((size_t)c.h * c.w)}, cb = ca;
    for (int y = 0; y < c.h; ++y) for (int x = 0; x < c.w; ++x) { ca.v[(size_t)y * c.w + x] = A.at(c.y + y, c.x + x); cb.v[(size_t)y * c.w + x] = Bm.at(c.y + y, c.x + x); }
    SdSeedOut o; const auto s = phasecorr(ca, cb, &o.gap); o.raw[0] = o.s[0] = s.first; o.raw[1] = o.s[1] = s.second;
    if (s != std::pair<int, int>{0, 0} && sdSeedCost(A, Bm, 0, 0) < sdSeedCost(A, Bm, s.first, s.second)) { o.s[0] = o.s[1] = 0; o.fallback = true; }
    return o;
}
// np.gradient (edge_order 1, unit spacing) along y and x; T = float (float32 input) or double.
template <class T> void gradient(const std::vector<T>& f, int H, int W, std::vector<T>& gy, std::vector<T>& gx)
{
    gy.assign((size_t)H * W, 0); gx.assign((size_t)H * W, 0); auto F = [&](int y, int x) { return f[(size_t)y * W + x]; };
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) { size_t p = (size_t)y * W + x;
        gy[p] = y == 0 ? (T)(F(1, x) - F(0, x)) : (y == H - 1 ? (T)(F(H - 1, x) - F(H - 2, x)) : (T)((T)(F(y + 1, x) - F(y - 1, x)) / (T)2));
        gx[p] = x == 0 ? (T)(F(y, 1) - F(y, 0)) : (x == W - 1 ? (T)(F(y, W - 1) - F(y, W - 2)) : (T)((T)(F(y, x + 1) - F(y, x - 1)) / (T)2)); }
}
inline Img hpf(const Img& x) { Img g = gauss2(x, 2.0), o{x.H, x.W, std::vector<float>(x.v.size())}; for (size_t i = 0; i < o.v.size(); ++i) o.v[i] = x.v[i] - g.v[i]; return o; }
inline std::vector<double> sobel(const Img& A)
{
    Img g = gauss2(A, kEdgeSigma); std::vector<double> d(g.v.begin(), g.v.end()), gy, gx, o(d.size()); gradient(d, A.H, A.W, gy, gx);
    for (size_t i = 0; i < o.size(); ++i) o[i] = std::hypot(gx[i], gy[i]); return o;
}
inline double nppct(std::vector<double> v, double q)   // numpy 'linear' percentile incl. its _lerp (t >= 0.5 -> b - d*(1-t))
{
    std::sort(v.begin(), v.end()); double vi = (q / 100.0) * double(v.size() - 1); double pv = std::floor(vi); size_t lo = (size_t)pv, hi = std::min(lo + 1, v.size() - 1);
    double t = vi - pv, a = v[lo], b = v[hi], d = b - a; return t >= 0.5 ? b - d * (1 - t) : a + d * t;
}
struct Unit { int seed[2][2]; double pcgap[2]; double edgeMax = 0; std::vector<double> em; std::vector<int> fb; std::vector<float> fm; std::vector<double> pb, ge, lvl; std::vector<Likes> likes;
              std::vector<float> fl[2][2]; Img W[2], Avg; std::vector<double> S; Img hpG; std::vector<double> es[2]; };
// The grain of block (y0, x0) beside itself. a and b = either neighbour less the centre: what they share is the centre's own grain, which nothing has resampled (the
// neighbours' is independent of it and of each other). Each less its block's mean, so a change of light does not count; both ways round, inside the block only
inline Likes likesOf(const Img& a, const Img& b, int y0, int x0)
{
    constexpr int B = kBlock; double ma = 0, mb = 0;
    for (int y = 0; y < B; ++y) for (int x = 0; x < B; ++x) { ma += double(a.at(y0 + y, x0 + x)); mb += double(b.at(y0 + y, x0 + x)); }
    ma /= B * B; mb /= B * B;
    auto apart = [&](int dy, int dx) { double s = 0;
        for (int y = y0; y < y0 + B - dy; ++y) for (int x = x0; x < x0 + B - dx; ++x)
            s += (double(a.at(y, x)) - ma) * (double(b.at(y + dy, x + dx)) - mb) + (double(a.at(y + dy, x + dx)) - ma) * (double(b.at(y, x)) - mb);
        return s / (2 * (B - dy) * (B - dx)); };
    return {apart(0, 0), apart(0, 1), apart(0, 2), apart(1, 0), apart(2, 0)};
}
// the blocks of a unit as the back end takes them: t = its triplet, j(i) = the tile of its i-th flat block
template <class J> void blocksOf(const Unit& u, int64_t t, J j, std::vector<Block>& to)
{
    for (size_t i = 0; i < u.fb.size(); ++i) to.push_back({u.pb[i], u.fm[i], u.ge[i], u.lvl[i], t, j(i), u.likes[i]});
}
// frontUnit = phasecorr + align per neighbour, then frontRest: the warp, Avg, sobel / flat mask, hp, per-block pb / fm / ge / lvl.
inline Unit frontRest(Unit u, const Img& G, const Img& N0, const Img& N1, bool full);
// path: 1 = the verbatim (P365-checked) search, the tests' reference; else the fast one.
// recOut (tests): every search's per-tile argmin / best / second-best cost, both neighbours in order.
inline Unit frontUnit(const Img& G, const Img& N0, const Img& N1, bool full, int path = 0, std::vector<Rec>* recOut = nullptr)
{
    Unit u; const Img* N[2] = {&N0, &N1};
    const bool fast = path != 1;
    for (int k = 0; k < 2; ++k) {
        auto s = phasecorr(G, *N[k], &u.pcgap[k]); u.seed[k][0] = s.first; u.seed[k][1] = s.second; std::vector<Rec> rec; std::vector<double>& es = u.es[k];
        auto fl = align(G, *N[k], s.first, s.second, kMeterRC, kMeterRF, rec, &es, fast);
        if (recOut) recOut->insert(recOut->end(), rec.begin(), rec.end()); for (double e : es) u.edgeMax = std::max(u.edgeMax, e);
        u.fl[k][0] = std::move(fl.first); u.fl[k][1] = std::move(fl.second); }
    return frontRest(std::move(u), G, N0, N1, full);
}
// P826g (grain SD path R2): one SD unit = the whole (active) picture: per neighbour the SD seed (SdSeed: pow2 crop phasecorr + {seed, 0} cost
// check, s775.seed_fix), then align and frontRest as frontUnit. j (out) = SdLabel of each flat block (2x2 cell; frontRest's grid: EV 96, B 16).
// A picture under 208 px in a dimension has no blocks: an empty unit (frontRest's percentile needs one block).
inline Unit frontUnitSd(const Img& G, const Img& N0, const Img& N1, std::vector<int64_t>& j, int path = 0)
{
    Unit u; const Img* N[2] = {&N0, &N1}; j.clear();
    if (std::min(G.H, G.W) < 2 * kRim + kBlock) return u;
    const bool fast = path != 1;
    for (int k = 0; k < 2; ++k) {
        const SdSeedOut s = SdSeed(G, *N[k]); u.seed[k][0] = s.s[0]; u.seed[k][1] = s.s[1]; u.pcgap[k] = s.gap; std::vector<Rec> rec; std::vector<double>& es = u.es[k];
        auto fl = align(G, *N[k], s.s[0], s.s[1], kMeterRC, kMeterRF, rec, &es, fast);
        for (double e : es) u.edgeMax = std::max(u.edgeMax, e);
        u.fl[k][0] = std::move(fl.first); u.fl[k][1] = std::move(fl.second); }
    u = frontRest(std::move(u), G, N0, N1, false);
    const int nx = (G.W - 2 * kRim - kBlock) / kBlock + 1;
    for (int i : u.fb) j.push_back(SdLabel(kRim + (i % nx) * kBlock, kRim + (i / nx) * kBlock, kBlock, G.W, G.H));
    return u;
}
inline Unit frontRest(Unit u, const Img& G, const Img& N0, const Img& N1, bool full)
{
    const int B = kBlock, EV = kRim, H = G.H, Wd = G.W; const Img* N[2] = {&N0, &N1};
    for (int k = 0; k < 2; ++k) u.W[k] = warp_bic(*N[k], u.fl[k][0], u.fl[k][1]);
    u.Avg = Img{H, Wd, std::vector<float>(G.v.size())};
    for (size_t i = 0; i < G.v.size(); ++i) u.Avg.v[i] = ((G.v[i] + u.W[0].v[i]) + u.W[1].v[i]) / float(kSlots);
    u.S = sobel(u.Avg); std::vector<std::pair<int, int>> bl;
    for (int y = EV; y <= H - EV - B; y += B) for (int x = EV; x <= Wd - EV - B; x += B) bl.push_back({y, x});
    for (auto& b : bl) { double m = kLowest; for (int y = 0; y < B; ++y) for (int x = 0; x < B; ++x) m = std::max(m, u.S[(size_t)(b.first + y) * Wd + b.second + x]); u.em.push_back(m); }
    double thr = nppct(u.em, kFlatPct); for (int i = 0; i < (int)bl.size(); ++i) if (u.em[i] <= thr) u.fb.push_back(i);
    Img D[2], P[2]; for (int k = 0; k < 2; ++k) { D[k] = Img{H, Wd, std::vector<float>(G.v.size())}; for (size_t i = 0; i < G.v.size(); ++i) D[k].v[i] = u.W[k].v[i] - G.v[i]; P[k] = hpf(D[k]); }
    Img g2a = gauss2(u.Avg, 2.0); std::vector<float> gy, gx; gradient(g2a.v, H, Wd, gy, gx); std::vector<float> e2(gy.size());
    for (size_t i = 0; i < e2.size(); ++i) e2[i] = gy[i] * gy[i] + gx[i] * gx[i];
    for (int i : u.fb) { int y0 = bl[i].first, x0 = bl[i].second; double sp = 0, se = 0, sl = 0, mv[4] = {0, 0, 0, 0};
        for (int y = 0; y < B; ++y) for (int x = 0; x < B; ++x) { size_t p = (size_t)(y0 + y) * Wd + x0 + x;
            sp += (double)P[0].v[p] * (double)P[1].v[p]; se += (double)e2[p]; sl += (double)G.v[p]; for (int q = 0; q < 4; ++q) mv[q] += (double)u.fl[q / 2][q % 2][p]; }
        float f = 0; for (int q = 0; q < 4; ++q) { float m = (float)(mv[q] / (B * B)); f = std::max(f, std::fabs(m - std::nearbyint(m))); }
        u.fm.push_back(f); u.pb.push_back(sp / (B * B)); u.ge.push_back(se / (B * B)); u.lvl.push_back(sl / (B * B)); u.likes.push_back(likesOf(D[0], D[1], y0, x0)); }
    if (full) u.hpG = hpf(G); else { u.S.clear(); u.Avg.v.clear(); }
    return u;
}
}   // namespace pushmpc::grainmeter::ref::fe

PM_EXACT_FLOAT_END
