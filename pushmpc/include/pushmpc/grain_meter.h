// TEST ONLY (P386, grain meter step b; PUSHMPC_TEST_GRAIN_METER=1, see grain_meter_capture.h): the grain meter's maths and the
// worker thread that runs them on the read-back tiles, off the render path.
// ref::      the CPU reference's back end (motion gate, rule G3, luma bands, rule A, cluster bootstrap, sparse-band inheritance,
//            clip state) and ref::fe:: its pixel front end (phasecorr seed, REG16 align RF 8, warp_bic, flat mask, per-block
//            pb / fm / ge / lvl), lifted verbatim from pushmpc/tools/grain_meter_ref.cpp at 12d2aae (track grain/meter-tool),
//            where they were checked against the Python reference (P365: every band's state exact, levels within 1.8e-7).
// Worker:    takes a triplet of 16 tiles (3 slots stacked as the capture's staging texture), converts it to 10-bit codes and
//            checksums it first (the caller may release its buffer then), runs the front end one tile at a time at the
//            caller's thread priority, and once per shot (its 4th triplet, a newer shot, or Drain) the back end; it logs the
//            checksums per triplet and the per-band table + clip state per shot.
// Header-only so the filter's auto_test checks it on the reference tiles without a GPU.
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include "grain_meter_capture.h"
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

namespace pushmpc::grainmeter::ref {
constexpr int NB = 6;
constexpr double E[NB + 1] = {64, 192, 320, 448, 576, 704, 940.01};
inline constexpr const char* NAMES[NB] = {"64-192", "192-320", "320-448", "448-576", "576-704", "704-940"};
constexpr int R = 4000;
constexpr uint64_t SEED = 3450;
constexpr double FLOOR = 1.5;

struct Block { double pb; float fm; double ge, lvl; int64_t t, j; };
struct Band {
    int n = 0, nTrip = 0, nTiles5 = 0; bool decidable = false;
    int tc[16] = {};   // P790g TEST ONLY: flat blocks per tile in this band (logged with PUSHMPC_TEST_GRAIN_METER_TILE_COUNTS=1)
    double sigma = NAN, ciLo = NAN, ciHi = NAN, level = 0, levelOut = 0, nanShare = 0;
    std::string state, stateOut;
};
struct Result { Band b[NB]; std::string clip; int gated = 0, ruleDrops = 0, clippedLo = 0, clippedHi = 0; };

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
        bool keepRule = !g3 || (b.ge <= 17.0 || b.fm <= 0.10f);
        if (b.fm <= 0.20f) { ++res.gated; if (!keepRule) ++res.ruleDrops; }
        if (keepRule) { D.push_back(b); tiles.insert(b.j); }
    }
    std::vector<const Block*> k; std::map<int64_t, int> ci;
    for (const Block& b : D) if (b.fm <= 0.20f) { k.push_back(&b); ci.emplace(b.t * 100 + b.j, 0); }
    int nc = 0; for (auto& kv : ci) kv.second = nc++;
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
        for (const auto& [q, c] : tc) if (q >= 0 && q < 16) e.tc[q] = c;
        for (int64_t q : tiles) if (tc[q] >= 5) ++e.nTiles5;
        e.decidable = e.n >= 20 && e.nTrip >= 3 && e.nTiles5 >= 2;
        if (e.n) {
            e.sigma = ss(sum / e.n, khp); e.ciLo = pct(bs[m], 2.5); e.ciHi = pct(bs[m], 97.5);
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

template <class T> bool readBin(const std::string& p, std::vector<T>& v, size_t n)
{
    std::ifstream f(p, std::ios::binary); v.resize(n);
    return bool(f.read(reinterpret_cast<char*>(v.data()), std::streamsize(n * sizeof(T))));
}

inline void print(const Result& r)
{
    for (int m = 0; m < NB; ++m) {
        const Band& e = r.b[m];
        std::printf("BAND\t%s\t%d\t%d\t%d\t%d\t%.10f\t%.10f\t%.10f\t%s\t%s\t%.10f\t%.4f\n", NAMES[m], e.n, e.nTrip, e.nTiles5, int(e.decidable),
                    e.sigma, e.ciLo, e.ciHi, e.state.empty() ? "-" : e.state.c_str(), e.stateOut.c_str(), e.levelOut, e.nanShare);
    }
    std::printf("CLIP\t%s\nLIMITS\tgated %d\trule_drops %d\tclipped_lo %d\tclipped_hi %d\n", r.clip.c_str(), r.gated, r.ruleDrops, r.clippedLo, r.clippedHi);
}

inline int selftest()
{
    const double khp = 0.5; int fails = 0;
    auto chk = [&](bool ok, const char* what) { std::printf("SELFTEST %s %s\n", ok ? "PASS" : "FAIL", what); fails += !ok; };
    // A: constant pb in band 192-320 over 3 triplets x 2 tiles x 5 blocks -> exact level, zero-width CI, grain.
    std::vector<Block> a; for (int t = 0; t < 3; ++t) for (int j = 0; j < 2; ++j) for (int i = 0; i < 5; ++i) a.push_back({8.0, 0.0f, 0.0, 250.0, t, j});
    Result ra = meter(a, khp, true); double lv = std::sqrt(8.0 / khp);
    chk(ra.b[1].decidable && std::fabs(ra.b[1].sigma - lv) < 1e-12 && std::fabs(ra.b[1].ciHi - ra.b[1].ciLo) < 1e-12 && ra.b[1].state == "grain", "constant pb: exact level, zero-width CI, grain");
    // B: same with 19 blocks -> sparse (n < 20), clip abstain.
    std::vector<Block> b(a.begin(), a.begin() + 19); for (int i = 0; i < 19; ++i) b[i].t = i % 3, b[i].j = i % 2;
    Result rb = meter(b, khp, true); chk(!rb.b[1].decidable && rb.b[1].n == 19 && rb.clip == "abstain", "n 19 -> sparse, abstain");
    // C: decided bands 0 (pb 2) and 2 (pb 8), band 1 sparse -> tie, inherits the lower level (band 0).
    std::vector<Block> c; for (int t = 0; t < 3; ++t) for (int j = 0; j < 2; ++j) for (int i = 0; i < 5; ++i) { c.push_back({2.0, 0.0f, 0.0, 100.0, t, j}); c.push_back({8.0, 0.0f, 0.0, 400.0, t, j}); }
    c.push_back({50.0, 0.0f, 0.0, 250.0, 0, 0});
    Result rc = meter(c, khp, true); chk(!rc.b[1].decidable && std::fabs(rc.b[1].levelOut - std::sqrt(2.0 / khp)) < 1e-12 && rc.b[1].stateOut == "grain(from 64-192)", "distance tie -> lower level");
    // D: gates: fm 0.25 dropped by motion; ge 30 with fm 0.15 dropped by G3 only; luma 1000 clipped into the top band.
    std::vector<Block> d = {{1, 0.25f, 0, 250, 0, 0}, {1, 0.15f, 30, 250, 0, 0}, {1, 0.05f, 30, 1000, 0, 0}};
    Result rd = meter(d, khp, true); Result rn = meter(d, khp, false);
    chk(rd.gated == 2 && rd.ruleDrops == 1 && rd.b[5].n == 1 && rd.clippedHi == 1 && rn.b[1].n == 1, "motion gate, G3, top-band clip");
    // E: clean decision: tiny pb -> CI high < 1.5 -> clean, clip clean.
    for (Block& x : a) x.pb = 0.01; Result re = meter(a, khp, true); chk(re.b[1].state == "clean" && re.clip == "clean", "tiny pb -> clean");
    return fails ? 1 : 0;
}
}   // namespace pushmpc::grainmeter::ref

namespace pushmpc::grainmeter::ref::fe {
struct Img { int H = 0, W = 0; std::vector<float> v; float at(int y, int x) const { return v[(size_t)y * W + x]; } };
struct Fld { int ny = 0, nx = 0; std::vector<float> v; float& at(int y, int x, int c) { return v[((size_t)y * nx + x) * 2 + c]; }
             float at(int y, int x, int c) const { return v[((size_t)y * nx + x) * 2 + c]; } };
static int clampi(int a, int lo, int hi) { return a < lo ? lo : (a > hi ? hi : a); }
// numpy pairwise_sum order for a contiguous float64 vector of n <= 128 (n < 8: sequential; else 8 accumulators, tree, then the tail).
static double npsum(const std::vector<double>& a)
{
    size_t n = a.size(); if (n < 8) { double r = 0; for (double v : a) r += v; return r; }
    double r[8]; for (int k = 0; k < 8; ++k) r[k] = a[k]; size_t i = 8;
    for (; i < n - (n % 8); i += 8) for (int k = 0; k < 8; ++k) r[k] += a[i + k];
    double res = ((r[0] + r[1]) + (r[2] + r[3])) + ((r[4] + r[5]) + (r[6] + r[7])); for (; i < n; ++i) res += a[i]; return res;
}
inline Img gauss2(const Img& f, double sg)
{
    int r = (int)(3 * sg + 0.5), n = 2 * r + 1; std::vector<double> kd(n);
    for (int i = 0; i < n; ++i) { double x = (i - r) / sg; kd[i] = std::exp(-0.5 * (x * x)); }
    double s = npsum(kd);
    std::vector<float> k(n); for (int i = 0; i < n; ++i) k[i] = (float)(kd[i] / s);
    int H = f.H, W = f.W, HP = H + 2 * r; std::vector<float> h((size_t)HP * W);
    for (int y = 0; y < HP; ++y) { int sy = clampi(y - r, 0, H - 1);
        for (int x = 0; x < W; ++x) { float a = 0.0f; for (int i = 0; i < n; ++i) a = a + k[i] * f.at(sy, clampi(x + i - r, 0, W - 1)); h[(size_t)y * W + x] = a; } }
    Img o{H, W, std::vector<float>((size_t)H * W)};
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) { float a = 0.0f; for (int i = 0; i < n; ++i) a = a + k[i] * h[(size_t)(y + i) * W + x]; o.v[(size_t)y * W + x] = a; }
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
    for (int i = 0; i < o.ny; ++i) for (int j = 0; j < o.nx; ++j) for (int c = 0; c < 2; ++c) {
        float a = ay[i], b = ax[j], ma = 1.0f - a, mb = 1.0f - b;
        o.at(i, j, c) = ((F.at(y0[i], x0[j], c) * ma * mb + F.at(y1[i], x0[j], c) * a * mb) + F.at(y0[i], x1[j], c) * ma * b) + F.at(y1[i], x1[j], c) * a * b; }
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
        int y0 = std::min((int)std::floor(sy), H - 2), x0 = std::min((int)std::floor(sx), W - 2); double ay = (double)sy - y0, ax = (double)sx - x0;
        o[(size_t)y * W + x] = (((double)im.at(y0, x0) * (1 - ay) * (1 - ax) + (double)im.at(y0 + 1, x0) * ay * (1 - ax)) + (double)im.at(y0, x0 + 1) * (1 - ay) * ax) + (double)im.at(y0 + 1, x0 + 1) * ay * ax; }
    return o;
}
static float keys(double t, double a = -0.5)
{
    t = std::fabs(t); double t2 = t * t, t3 = t2 * t;
    return (float)(t <= 1 ? ((a + 2) * t3 - (a + 3) * t2) + 1 : (t < 2 ? ((a * t3 - (5 * a) * t2) + (8 * a) * t) - 4 * a : 0.0));
}
inline Img warp_bic(const Img& im, const std::vector<float>& vy, const std::vector<float>& vx)
{
    int H = im.H, W = im.W; Img o{H, W, std::vector<float>((size_t)H * W)};
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
        size_t p = (size_t)y * W + x; float sy = (float)y + vy[p], sx = (float)x + vx[p];
        sy = sy < 0 ? 0.0f : (sy > H - 1 ? (float)(H - 1) : sy); sx = sx < 0 ? 0.0f : (sx > W - 1 ? (float)(W - 1) : sx);
        int y0 = (int)std::floor(sy), x0 = (int)std::floor(sx); double ty = (double)sy - y0, tx = (double)sx - x0; float wy[4], wx[4];
        for (int k = 0; k < 4; ++k) { wy[k] = keys(ty - (k - 1)); wx[k] = keys(tx - (k - 1)); }
        float out = 0.0f;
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
// P432 (P425 F + FD): the fast search. Block sums of squared differences in fp32 (SIMD across adjacent dx: SSE2 4 lanes, AVX2 8 lanes
// when the CPU has it; each lane sums in the verbatim order, so SSE2 = AVX2 = scalar bitwise), the 2x2 tile sum and penalty in double
// as before. act (optional): only tiles with act[t] are searched (the caller fills the others). Accepted vs the verbatim search by the
// ruling of 12-05 17:40: band table exact, levels <= 0.01, block-bar misses only from float-level cost ties.
inline bool HasAvx2()
{
#if defined(PUSHMPC_GM_X86)
    static const bool on = [] {
#if defined(_MSC_VER) && !defined(__clang__)
        int r[4]; __cpuid(r, 0); if (r[0] < 7) return false; __cpuid(r, 1); if (!(r[2] & (1 << 27)) || !(r[2] & (1 << 28))) return false;
        if ((_xgetbv(0) & 6) != 6) return false; __cpuidex(r, 7, 0); return (r[1] & (1 << 5)) != 0;
#else
        return __builtin_cpu_supports("avx2") != 0;
#endif
    }();
    return on;
#else
    return false;
#endif
}
// TEST ONLY: PUSHMPC_TEST_GRAIN_VERBATIM=1 runs the verbatim (P365-checked) search instead, for comparison
inline bool VerbatimSearch() { static const bool on = [] {
#if defined(_MSC_VER)
#pragma warning(suppress : 4996)
#endif
        const char* v = std::getenv("PUSHMPC_TEST_GRAIN_VERBATIM"); return v && std::string(v) == "1"; }(); return on; }
inline const char* FastPathName() { return VerbatimSearch() ? "verbatim" : (HasAvx2() ? "fast AVX2" : "fast SSE2"); }
#if defined(PUSHMPC_GM_X86)
PUSHMPC_GM_AVX2_FN inline int bsAvx2(float* bs, size_t stride, const float* wp, size_t WP, const float* L, int W, int H, int bY, int bX, int S, int dy, int n)
{
    int ix = 0;
    for (; ix + 8 <= n; ix += 8) { __m256 acc = _mm256_setzero_ps();
        for (int yy = 0; yy < S; ++yy) { int y = bY * S + yy; const float* wr = wp + (size_t)clampi(y + dy, 0, H - 1) * WP + ix; const float* lr = L + (size_t)y * W;
            for (int xx = 0; xx < S; ++xx) { int x = bX * S + xx; __m256 d = _mm256_sub_ps(_mm256_set1_ps(lr[x]), _mm256_loadu_ps(wr + x)); acc = _mm256_add_ps(acc, _mm256_mul_ps(d, d)); } }
        alignas(32) float o[8]; _mm256_store_ps(o, acc); for (int k = 0; k < 8; ++k) bs[(size_t)(ix + k) * stride] = o[k]; }
    return ix;
}
inline int bsSse2(float* bs, size_t stride, const float* wp, size_t WP, const float* L, int W, int H, int bY, int bX, int S, int dy, int n, int ix)
{
    for (; ix + 4 <= n; ix += 4) { __m128 acc = _mm_setzero_ps();
        for (int yy = 0; yy < S; ++yy) { int y = bY * S + yy; const float* wr = wp + (size_t)clampi(y + dy, 0, H - 1) * WP + ix; const float* lr = L + (size_t)y * W;
            for (int xx = 0; xx < S; ++xx) { int x = bX * S + xx; __m128 d = _mm_sub_ps(_mm_set1_ps(lr[x]), _mm_loadu_ps(wr + x)); acc = _mm_add_ps(acc, _mm_mul_ps(d, d)); } }
        alignas(16) float o[4]; _mm_store_ps(o, acc); for (int k = 0; k < 4; ++k) bs[(size_t)(ix + k) * stride] = o[k]; }
    return ix;
}
#endif
template <class T> Srch searchF(const Img& Lt, const std::vector<T>& Wn, int R, int S, double lam, double bias, const std::vector<uint8_t>* act)
{
    int H = Lt.H, W = Lt.W, by = H / S, bx = W / S; Srch s; s.R = R; s.ny = by - 1; s.nx = bx - 1; int n = 2 * R + 1, nt = s.ny * s.nx, nb = by * bx;
    int WP = W + 2 * R; std::vector<float> wp((size_t)H * WP);
    for (int y = 0; y < H; ++y) for (int i = 0; i < WP; ++i) wp[(size_t)y * WP + i] = (float)Wn[(size_t)y * W + clampi(i - R, 0, W - 1)];
    std::vector<uint8_t> need(nb, act ? 0 : 1);
    if (act) for (int t = 0; t < nt; ++t) if ((*act)[t]) { int ty = t / s.nx, tx = t % s.nx; need[ty * bx + tx] = need[(ty + 1) * bx + tx] = need[ty * bx + tx + 1] = need[(ty + 1) * bx + tx + 1] = 1; }
    std::vector<float> bs((size_t)n * n * nb, 0.0f); [[maybe_unused]] const bool avx = HasAvx2();
    for (int iy = 0; iy < n; ++iy) { int dy = iy - R;
        for (int b = 0; b < nb; ++b) { if (!need[b]) continue; int bY = b / bx, bX = b % bx; int ix = 0; float* out = bs.data() + (size_t)iy * n * nb + b;
#if defined(PUSHMPC_GM_X86)
            if (avx) ix = bsAvx2(out, (size_t)nb, wp.data(), (size_t)WP, Lt.v.data(), W, H, bY, bX, S, dy, n);
            ix = bsSse2(out, (size_t)nb, wp.data(), (size_t)WP, Lt.v.data(), W, H, bY, bX, S, dy, n, ix);
#endif
            for (; ix < n; ++ix) { float a = 0.0f;
                for (int yy = 0; yy < S; ++yy) { int y = bY * S + yy; const float* wr = wp.data() + (size_t)clampi(y + dy, 0, H - 1) * WP + ix; const float* lr = Lt.v.data() + (size_t)y * W;
                    for (int xx = 0; xx < S; ++xx) { int x = bX * S + xx; float d = lr[x] - wr[x]; a = a + d * d; } }
                out[(size_t)ix * nb] = a; } } }
    double npx = (double)(2 * S) * (2 * S); s.C.assign((size_t)n * n * nt, 0.0f);
    for (int q = 0; q < n * n; ++q) { int dy = q / n - R, dx = q % n - R; double pen = (1e-3 + lam * npx) * (dy * dy + dx * dx); const float* B = bs.data() + (size_t)q * nb;
        for (int t = 0; t < nt; ++t) { if (act && !(*act)[t]) continue; int ty = t / s.nx, tx = t % s.nx;
            double c = (((double)B[ty * bx + tx] + (double)B[(ty + 1) * bx + tx]) + (double)B[ty * bx + tx + 1]) + (double)B[(ty + 1) * bx + tx + 1];
            float v = (float)(c + pen); if (q == R * n + R) v = v * (float)bias; s.C[(size_t)q * nt + t] = v; } }
    s.d = Fld{s.ny, s.nx, std::vector<float>((size_t)nt * 2, 0.0f)}; s.jy.assign(nt, R); s.jx.assign(nt, R); s.bc.assign(nt, INFINITY); s.sc.assign(nt, INFINITY); s.edge.assign(nt, 0);
    for (int t = 0; t < nt; ++t) { if (act && !(*act)[t]) continue;
        int k = 0; float bv = s.C[t]; for (int q = 1; q < n * n; ++q) if (s.C[(size_t)q * nt + t] < bv) { bv = s.C[(size_t)q * nt + t]; k = q; }
        float sv = INFINITY; for (int q = 0; q < n * n; ++q) if (q != k && s.C[(size_t)q * nt + t] < sv) sv = s.C[(size_t)q * nt + t];
        s.jy[t] = k / n; s.jx[t] = k % n; s.bc[t] = bv; s.sc[t] = sv; s.edge[t] = s.jy[t] == 0 || s.jy[t] == 2 * R || s.jx[t] == 0 || s.jx[t] == 2 * R;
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
    Fld o{F.ny, F.nx, std::vector<float>(F.v.size())}; float w[9];
    for (int y = 0; y < F.ny; ++y) for (int x = 0; x < F.nx; ++x) for (int c = 0; c < 2; ++c) { int q = 0;
        for (int a = -1; a <= 1; ++a) for (int b = -1; b <= 1; ++b) w[q++] = F.at(clampi(y + a, 0, F.ny - 1), clampi(x + b, 0, F.nx - 1), c);
        std::nth_element(w, w + 4, w + 9); o.at(y, x, c) = w[4]; }
    return o;
}
static float medianf(std::vector<float> v)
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
            Srch s = fast ? searchF(Lt[l], Wn, R, S, lm, 0.98, dd ? &act : nullptr) : search(Lt[l], Wn, R, S, lm, 0.98);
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
static void fft1(std::vector<std::complex<double>>& a, bool inv)   // iterative radix-2, n a power of 2
{
    size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) { size_t bit = n >> 1; for (; j & bit; bit >>= 1) j ^= bit; j ^= bit; if (i < j) std::swap(a[i], a[j]); }
    for (size_t len = 2; len <= n; len <<= 1) { double ang = 2 * 3.14159265358979323846 / double(len) * (inv ? 1 : -1); std::complex<double> wl(std::cos(ang), std::sin(ang));
        for (size_t i = 0; i < n; i += len) { std::complex<double> w(1); for (size_t k = 0; k < len / 2; ++k) { auto u = a[i + k], v = a[i + k + len / 2] * w; a[i + k] = u + v; a[i + k + len / 2] = u - v; w *= wl; } } }
    if (inv) for (auto& x : a) x /= double(n);
}
static void fft2(std::vector<std::complex<double>>& a, int h, int w, bool inv)
{
    std::vector<std::complex<double>> r(w), c(h);
    for (int y = 0; y < h; ++y) { for (int x = 0; x < w; ++x) r[x] = a[(size_t)y * w + x]; fft1(r, inv); for (int x = 0; x < w; ++x) a[(size_t)y * w + x] = r[x]; }
    for (int x = 0; x < w; ++x) { for (int y = 0; y < h; ++y) c[y] = a[(size_t)y * w + x]; fft1(c, inv); for (int y = 0; y < h; ++y) a[(size_t)y * w + x] = c[y]; }
}
// m0c.phasecorr(A, B): 4x4 means, minus mean, Hann window, normalised cross power, integer argmax (first max), x4. gap = top-two peak gap.
inline std::pair<int, int> phasecorr(const Img& A, const Img& Bm, double* gap = nullptr)
{
    int h = A.H / 4 * 4, w = A.W / 4 * 4, qh = h / 4, qw = w / 4; std::vector<std::complex<double>> F[2];
    std::vector<double> wy(qh), wx(qw); for (int i = 0; i < qh; ++i) wy[i] = 0.5 - 0.5 * std::cos(2 * 3.14159265358979323846 * i / (qh - 1));
    for (int i = 0; i < qw; ++i) wx[i] = 0.5 - 0.5 * std::cos(2 * 3.14159265358979323846 * i / (qw - 1));
    const Img* Z[2] = {&A, &Bm};
    for (int k = 0; k < 2; ++k) { std::vector<double> q((size_t)qh * qw); double m = 0;
        for (int y = 0; y < qh; ++y) for (int x = 0; x < qw; ++x) { double s = 0; for (int a = 0; a < 4; ++a) for (int b = 0; b < 4; ++b) s += Z[k]->at(4 * y + a, 4 * x + b);
            q[(size_t)y * qw + x] = (double)(float)(s / 16.0); m += q[(size_t)y * qw + x]; }
        m /= double(q.size()); F[k].resize(q.size());
        for (int y = 0; y < qh; ++y) for (int x = 0; x < qw; ++x) F[k][(size_t)y * qw + x] = (q[(size_t)y * qw + x] - m) * (wy[y] * wx[x]);
        fft2(F[k], qh, qw, false); }
    std::vector<std::complex<double>> X(F[0].size());
    for (size_t i = 0; i < X.size(); ++i) { auto c = F[1][i] * std::conj(F[0][i]); X[i] = c / (std::abs(c) + 1e-9); }
    fft2(X, qh, qw, true); size_t bi = 0; double b1 = -1e300, b2 = -1e300;
    for (size_t i = 0; i < X.size(); ++i) { double v = X[i].real(); if (v > b1) { b2 = b1; b1 = v; bi = i; } else if (v > b2) b2 = v; }
    if (gap) *gap = b1 - b2;
    int iy = int(bi / qw), ix = int(bi % qw); int dy = iy < qh / 2 ? iy : iy - qh, dx = ix < qw / 2 ? ix : ix - qw; return {4 * dy, 4 * dx};
}
// P810g (grain SD path R1; NOTHING calls it yet): the SD seed of s784.py (s775.seed_fix): phasecorr on the centred power-of-two crop of the
// active picture, then a cost check on the quarter-mean grid overlap: candidates {seed, (0,0)}; (0,0) only when its mean squared difference
// is strictly lower (ties and an empty overlap keep the seed). cost = s775.cost: quarter means (4x4, as phasecorr: double sum, then float),
// the neighbour shifted by shift_int (edge clamp), margin max(|s|) // 4 + 1 quarter pixels per candidate, float difference squared in double,
// numpy pairwise mean. The tile path keeps plain phasecorr (its seeds feed the 4K / 1080p fnv gates).
static double nppairwise(const double* a, size_t n)   // numpy pairwise_sum (float64, contiguous): blocks of <= 128 as npsum, halves split at a multiple of 8
{
    if (n < 8) { double r = 0; for (size_t i = 0; i < n; ++i) r += a[i]; return r; }
    if (n <= 128) { double r[8]; for (int k = 0; k < 8; ++k) r[k] = a[k]; size_t i = 8;
        for (; i < n - (n % 8); i += 8) for (int k = 0; k < 8; ++k) r[k] += a[i + k];
        double res = ((r[0] + r[1]) + (r[2] + r[3])) + ((r[4] + r[5]) + (r[6] + r[7])); for (; i < n; ++i) res += a[i]; return res; }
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
    Img g = gauss2(A, 1.5); std::vector<double> d(g.v.begin(), g.v.end()), gy, gx, o(d.size()); gradient(d, A.H, A.W, gy, gx);
    for (size_t i = 0; i < o.size(); ++i) o[i] = std::hypot(gx[i], gy[i]); return o;
}
static double nppct(std::vector<double> v, double q)   // numpy 'linear' percentile incl. its _lerp (t >= 0.5 -> b - d*(1-t))
{
    std::sort(v.begin(), v.end()); double vi = (q / 100.0) * double(v.size() - 1); double pv = std::floor(vi); size_t lo = (size_t)pv, hi = std::min(lo + 1, v.size() - 1);
    double t = vi - pv, a = v[lo], b = v[hi], d = b - a; return t >= 0.5 ? b - d * (1 - t) : a + d * t;
}
struct Unit { int seed[2][2]; double pcgap[2]; double edgeMax = 0; std::vector<double> em; std::vector<int> fb; std::vector<float> fm; std::vector<double> pb, ge, lvl;
              std::vector<float> fl[2][2]; Img W[2], Avg; std::vector<double> S; Img hpG; std::vector<double> es[2]; };
// P520 (step 3c): frontUnit = phasecorr + align per neighbour (CPU, the default and the reference), then frontRest; frontUnitFlows = flows
// from outside (the GPU chain's read-back) + frontRest. frontRest: the warp, Avg, sobel / flat mask, hp, per-block pb / fm / ge / lvl.
inline Unit frontRest(Unit u, const Img& G, const Img& N0, const Img& N1, bool full);
// path: 0 = the default (fast; verbatim with the TEST ONLY env PUSHMPC_TEST_GRAIN_VERBATIM=1), 1 = verbatim, 2 = fast.
// recOut (tests): every search's per-tile argmin / best / second-best cost, both neighbours in order.
inline Unit frontUnit(const Img& G, const Img& N0, const Img& N1, bool full, int path = 0, std::vector<Rec>* recOut = nullptr)
{
    Unit u; const Img* N[2] = {&N0, &N1};
    const bool fast = path == 2 || (path == 0 && !VerbatimSearch());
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
    if (G.H < 2 * 96 + 16 || G.W < 2 * 96 + 16) return u;
    const bool fast = path == 2 || (path == 0 && !VerbatimSearch());
    for (int k = 0; k < 2; ++k) {
        const SdSeedOut s = SdSeed(G, *N[k]); u.seed[k][0] = s.s[0]; u.seed[k][1] = s.s[1]; u.pcgap[k] = s.gap; std::vector<Rec> rec; std::vector<double>& es = u.es[k];
        auto fl = align(G, *N[k], s.s[0], s.s[1], kMeterRC, kMeterRF, rec, &es, fast);
        for (double e : es) u.edgeMax = std::max(u.edgeMax, e);
        u.fl[k][0] = std::move(fl.first); u.fl[k][1] = std::move(fl.second); }
    u = frontRest(std::move(u), G, N0, N1, false);
    const int nx = (G.W - 2 * 96 - 16) / 16 + 1;
    for (int i : u.fb) j.push_back(SdLabel(96 + (i % nx) * 16, 96 + (i / nx) * 16, 16, G.W, G.H));
    return u;
}
// seeds / gaps as the GPU seed stage read them back; fl[k][0] = fy, fl[k][1] = fx of neighbour k (0 = N0, 1 = N1), H x W each (moved in).
// edgeMax = -1 and es empty: the search-edge share is not read back from the GPU (the worker does not use it).
inline Unit frontUnitFlows(const Img& G, const Img& N0, const Img& N1, const int seed[2][2], const double gap[2], std::vector<float> fl[2][2], bool full)
{
    Unit u; u.edgeMax = -1;
    for (int k = 0; k < 2; ++k) { u.seed[k][0] = seed[k][0]; u.seed[k][1] = seed[k][1]; u.pcgap[k] = gap[k]; u.fl[k][0] = std::move(fl[k][0]); u.fl[k][1] = std::move(fl[k][1]); }
    return frontRest(std::move(u), G, N0, N1, full);
}
inline Unit frontRest(Unit u, const Img& G, const Img& N0, const Img& N1, bool full)
{
    const int B = 16, EV = 96, H = G.H, Wd = G.W; const Img* N[2] = {&N0, &N1};
    for (int k = 0; k < 2; ++k) u.W[k] = warp_bic(*N[k], u.fl[k][0], u.fl[k][1]);
    u.Avg = Img{H, Wd, std::vector<float>(G.v.size())};
    for (size_t i = 0; i < G.v.size(); ++i) u.Avg.v[i] = ((G.v[i] + u.W[0].v[i]) + u.W[1].v[i]) / 3.0f;
    u.S = sobel(u.Avg); std::vector<std::pair<int, int>> bl;
    for (int y = EV; y <= H - EV - B; y += B) for (int x = EV; x <= Wd - EV - B; x += B) bl.push_back({y, x});
    for (auto& b : bl) { double m = -1e300; for (int y = 0; y < B; ++y) for (int x = 0; x < B; ++x) m = std::max(m, u.S[(size_t)(b.first + y) * Wd + b.second + x]); u.em.push_back(m); }
    double thr = nppct(u.em, 40); for (int i = 0; i < (int)bl.size(); ++i) if (u.em[i] <= thr) u.fb.push_back(i);
    Img D[2], P[2]; for (int k = 0; k < 2; ++k) { D[k] = Img{H, Wd, std::vector<float>(G.v.size())}; for (size_t i = 0; i < G.v.size(); ++i) D[k].v[i] = u.W[k].v[i] - G.v[i]; P[k] = hpf(D[k]); }
    Img g2a = gauss2(u.Avg, 2.0); std::vector<float> gy, gx; gradient(g2a.v, H, Wd, gy, gx); std::vector<float> e2(gy.size());
    for (size_t i = 0; i < e2.size(); ++i) e2[i] = gy[i] * gy[i] + gx[i] * gx[i];
    for (int i : u.fb) { int y0 = bl[i].first, x0 = bl[i].second; double sp = 0, se = 0, sl = 0, mv[4] = {0, 0, 0, 0};
        for (int y = 0; y < B; ++y) for (int x = 0; x < B; ++x) { size_t p = (size_t)(y0 + y) * Wd + x0 + x;
            sp += (double)P[0].v[p] * (double)P[1].v[p]; se += (double)e2[p]; sl += (double)G.v[p]; for (int q = 0; q < 4; ++q) mv[q] += (double)u.fl[q / 2][q % 2][p]; }
        float f = 0; for (int q = 0; q < 4; ++q) { float m = (float)(mv[q] / (B * B)); f = std::max(f, std::fabs(m - std::nearbyint(m))); }
        u.fm.push_back(f); u.pb.push_back(sp / (B * B)); u.ge.push_back(se / (B * B)); u.lvl.push_back(sl / (B * B)); }
    if (full) u.hpG = hpf(G); else { u.S.clear(); u.Avg.v.clear(); }
    return u;
}
}   // namespace pushmpc::grainmeter::ref::fe

namespace pushmpc::grainmeter {

constexpr double kKhp = 0.93534696102142334;   // the HP filter's gain (x - gauss2(x, 2) on white noise), P357 khp.txt

// the shot clock of the capture schedule: a shot starts at the first frame after Reset, a discontinuity or a new cut count.
// Reset at open and at close, so a new stream's first shot is shot 1.
struct ShotClock {
    bool started = false; uint64_t cuts = 0, k = 0, shot = 0;
    void Reset() { *this = ShotClock{}; }
    uint64_t Next(bool discontinuity, uint64_t cutsNow, bool* newShot = nullptr)   // frame index since the shot start
    {
        const bool n = !started || discontinuity || cutsNow != cuts;
        if (n) { started = true; cuts = cutsNow; k = 0; ++shot; }
        if (newShot) *newShot = n;
        return k++;
    }
};

// P530 (TEST ONLY): two cut sources feed the shot clock: the guard's count (FG on) and the merge's GPU cut flag. One real cut seen by both
// must start one shot: an increment of one source within N capture submits of an unmatched increment of the other (either order) is
// absorbed; a cut seen by one source only counts once. Two distinct cuts < N submits apart, each seen by one source only, count as one (known limit).
struct CutDedupe {
    static constexpr uint64_t N = 8;
    bool init = false; uint64_t g = 0, m = 0, eff = 0, sub = 0, absorbed = 0;
    uint64_t gPend = 0, mPend = 0, gAt = 0, mAt = 0;   // unmatched increments per source and the submit of the last one
    void Reset() { *this = CutDedupe{}; }
    // one call per capture submit; returns the effective cut count for ShotClock::Next; *absorbedNow = cuts absorbed in this call
    uint64_t Next(uint64_t guardNow, uint64_t mergeNow, bool discontinuity, uint64_t* absorbedNow = nullptr)
    {
        uint64_t ab = 0;
        if (!init || discontinuity) { init = true; gPend = mPend = 0; }
        else {
            if (gPend && sub - gAt > N) gPend = 0;
            if (mPend && sub - mAt > N) mPend = 0;
            for (uint64_t i = g; i < guardNow; ++i) { if (mPend) { --mPend; ++ab; } else { ++eff; ++gPend; gAt = sub; } }
            for (uint64_t i = m; i < mergeNow; ++i) { if (gPend) { --gPend; ++ab; } else { ++eff; ++mPend; mAt = sub; } }
        }
        g = guardNow; m = mergeNow; ++sub; absorbed += ab;
        if (absorbedNow) *absorbedNow = ab;
        return eff;
    }
};

// the per-band table as one log text: band, n, triplets, tiles>=5, decidable, sigma, CI, state, state out, level out; clip; limits
inline std::string FormatResult(const ref::Result& r)
{
    std::string s;
    for (int m = 0; m < ref::NB; ++m) {
        const ref::Band& e = r.b[m];
        s += std::format(" | {} n {} trip {} tiles5 {} dec {} sigma {:.6f} ci {:.6f}..{:.6f} {} -> {} level {:.6f}", ref::NAMES[m], e.n, e.nTrip, e.nTiles5, int(e.decidable),
                         e.sigma, e.ciLo, e.ciHi, e.state.empty() ? "-" : e.state, e.stateOut, e.levelOut);
    }
    s += std::format(" | clip {} | limits gated {} rule_drops {} clipped_lo {} clipped_hi {}", r.clip, r.gated, r.ruleDrops, r.clippedLo, r.clippedHi);
    return s;
}

enum class Sample { U16Codes, P010, NV12 };   // 10-bit codes as u16 (the reference dump) / P010 (codes << 6) / NV12 (8-bit, x 4)
// P520 (step 3c, TEST ONLY feed): a triplet's align flows from outside (the GPU chain's read-back), per tile: ok, the seeds and gaps of
// neighbour 0 (slot 0) and 1 (slot 2), fl[k][0] = fy, fl[k][1] = fx (512 x 512 each). A tile without ok runs the CPU phasecorr + align.
struct TileFlows { bool ok = false; int seed[2][2] = {}; double gap[2] = {}; std::vector<float> fl[2][2]; };
using TripFlows = std::vector<TileFlows>;   // kTiles entries

class Worker {
public:
    using Log = std::function<void(const std::string&)>;
    // log: one call per line (any thread: the worker's); onStart: runs first on the worker thread (e.g. its priority)
    // P506 threads: tile threads per triplet; 0 = PUSHMPC_TEST_GRAIN_METER_THREADS (TEST ONLY knob, default 1 = one tile at a time, clamp 1..16)
    explicit Worker(Log log, std::function<void()> onStart = {}, int threads = 0)
        : log_(std::move(log)), onStart_(std::move(onStart)), threads_(threads > 0 ? std::min(threads, 16) : ThreadsKnob()), th_([this] { if (onStart_) onStart_(); Run(); }) {}
    static int ThreadsKnob() { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_METER_THREADS"); return e ? std::clamp(std::atoi(e), 1, 16) : 1; }
    int Threads() const { return threads_; }
    ~Worker()   // P404: an open shot is dropped at close, but said so in the log (shot, triplets measured, tiles done, triplets still waiting)
    {
        { std::lock_guard l(mu_); stop_ = true; abort_.store(true); } cv_.notify_all(); th_.join();
        const size_t waiting = raw_.size() + work_.size() + blk_.size();
        const int partial = work_.empty() ? 0 : work_.front().next;
        if (trips_ > 0 || waiting > 0)
            log_(std::format("TEST ONLY grain meter: shot {} dropped at close, no table ({} triplet(s) measured, {} tile(s) of the next done, {} triplet(s) waiting)",
                             waiting ? (!work_.empty() ? work_.front().shot : !raw_.empty() ? raw_.front().shot : blk_.front().shot) : shot_, trips_, partial, waiting));
    }
    Worker(const Worker&) = delete; Worker& operator=(const Worker&) = delete;

    // a triplet (shot, triplet 0..3) in the capture's stacked layout (slot s, tile j at row s * 2048 + (j / 4) * 512, column (j % 4) * 512,
    // pitch bytes a row). The worker reads `data` until it stores 1 in *released (soon: before any meter maths); with released null it copies
    // it when accepted (tests). False (and nothing read) when a shot's 4 triplets already wait (about 50 MB of floats each): the caller counts it as skipped.
    // P520: flows (optional) = the triplet's align flows from outside (TileFlows); shotStart (optional) = the shot's first frame: the worker then
    // logs the time from it to the shot's first (early) table and to its final table, with a bit-level checksum of the block list.
    bool Submit(uint64_t shot, int triplet, const uint8_t* data, size_t pitch, Sample fmt, std::atomic<int>* released,
                std::shared_ptr<TripFlows> flows = {}, std::chrono::steady_clock::time_point shotStart = {})
    {
        Raw r{shot, triplet, data, pitch, fmt, released, {}, std::move(flows), shotStart};
        {   // P523: the queue-full check first, so a refused Submit reads nothing (also with released null); the test copy under the same lock
            std::lock_guard l(mu_); if (raw_.size() + work_.size() >= size_t(kTriplets)) return false;
            if (!released) { const size_t rows = size_t(kSlots) * 2048; r.own.assign(data, data + pitch * rows); r.data = r.own.data(); }
            raw_.push_back(std::move(r)); ++inFlight_; }
        cv_.notify_all();
        return true;
    }
    // P728g TEST ONLY (meter (c)): a triplet's flat blocks already derived from the GPU table (pb, fm, ge, lvl, j; t is set to kCentre[triplet]),
    // into the same meter() + Levels() as Submit. False when a shot's 4 triplets already wait (the caller counts it).
    // P826g: sd = an SD shot's triplet (0..13): t = SdCentre(triplet), queue limit kSdTriplets, SD close / early-publish rule.
    bool SubmitBlocks(uint64_t shot, int triplet, std::vector<ref::Block> blocks, std::chrono::steady_clock::time_point shotStart = {}, bool sd = false)
    {
        { std::lock_guard l(mu_); if (raw_.size() + work_.size() + blk_.size() >= size_t(sd ? kSdTriplets : kTriplets)) return false;
          blk_.push_back({shot, triplet, std::move(blocks), shotStart, sd}); ++inFlight_; }
        cv_.notify_all();
        return true;
    }
    // P826g (grain SD path R2): an SD triplet (0..13) as its three W x H luma pictures in codes (slot 0 = centre - 1, 1 = centre, 2 = centre + 1),
    // the whole active picture each: ONE unit per triplet (frontUnitSd, 2x2 cell labels), t = SdCentre(triplet). The SD shot closes at its 14th
    // triplet, a newer shot or Drain. False (nothing taken) when 14 triplets already wait. R3 feeds it from the capture's SD staging read.
    bool SubmitSd(uint64_t shot, int triplet, std::array<ref::fe::Img, kSlots> pics, std::chrono::steady_clock::time_point shotStart = {})
    {
        Trip t{shot, triplet, {}, 0, {}, shotStart, true};
        for (int s = 0; s < kSlots; ++s) t.slot[s].push_back(std::move(pics[size_t(s)]));
        { std::lock_guard l(mu_); if (raw_.size() + work_.size() + blk_.size() >= size_t(kSdTriplets)) return false;
          work_.push_back(std::move(t)); ++inFlight_; }
        cv_.notify_all();
        return true;
    }
    // P833g (grain SD path R3a): an SD triplet (0..13) in the capture's SD staging layout: one W x 3H luma plane, slot s (0..2) = the FULL W x H picture
    // at row SdSlotRow(s, H) (stride H rows), pitch bytes a row. The worker reads it (ConvertSd: the active rect over the triplet, even, each slot cropped
    // to it), stores 1 in *released, then measures it as SubmitSd. released null: copied when accepted (tests). False (nothing read) when 14 triplets wait.
    bool SubmitSdRaw(uint64_t shot, int triplet, const uint8_t* data, size_t pitch, Sample fmt, int w, int h, std::atomic<int>* released,
                     std::chrono::steady_clock::time_point shotStart = {})
    {
        if (w <= 0 || h <= 0) return false;
        Raw r{shot, triplet, data, pitch, fmt, released, {}, {}, shotStart, w, h};
        {   std::lock_guard l(mu_); if (raw_.size() + work_.size() + blk_.size() >= size_t(kSdTriplets)) return false;
            if (!released) { const size_t rows = size_t(kSlots) * size_t(h); r.own.assign(data, data + pitch * rows); r.data = r.own.data(); }
            raw_.push_back(std::move(r)); ++inFlight_; }
        cv_.notify_all();
        return true;
    }
    // waits until every submitted triplet is measured, then closes the open shot (its table is logged)
    void Drain()
    {
        std::unique_lock l(mu_);
        drain_ = true; cv_.notify_all();
        done_.wait(l, [this] { return !drain_; });
    }
    // P412: Drain with a bound: false when the worker has not finished within `max` (the caller then drops the shot)
    bool DrainFor(std::chrono::milliseconds max)
    {
        std::unique_lock l(mu_);
        drain_ = true; cv_.notify_all();
        return done_.wait_for(l, max, [this] { return !drain_; });
    }
    // P502 TEST ONLY (PUSHMPC_TEST_GRAIN_METER_SYNC_MS): waits until every submitted triplet is measured (an in-flight count, so a triplet
    // between its raw and work queues counts); does NOT close the open shot (the 4th triplet's last tile does). False on timeout.
    bool WaitIdleFor(std::chrono::milliseconds max)
    {
        std::unique_lock l(mu_);
        return done_.wait_for(l, max, [this] { return inFlight_ == 0; });
    }
    // the shots measured so far (shot, result), for tests
    std::vector<std::pair<uint64_t, ref::Result>> Results() { std::lock_guard l(mu_); return results_; }
    // P506 tests: the early tables (shot, triplets measured, result), published when rule A first decides; never in Results()
    struct EarlyTable { uint64_t shot; int trips; ref::Result res; };
    std::vector<EarlyTable> Early() { std::lock_guard l(mu_); return early_; }
    // P506 tests: keep each closed shot's block list ((t, j) order); call before the first Submit
    void KeepBlocks() { std::lock_guard l(mu_); keepBlocks_ = true; }
    std::vector<std::pair<uint64_t, std::vector<ref::Block>>> ShotBlocks() { std::lock_guard l(mu_); return shotBlocks_; }
    // P499 (2b-2): the merge levels of `shot` = the per-band levelOut of that shot's table (one frame-wide vector, never per tile);
    // P551: the merge's strength is pm::grain::MergeStrength of these (GrainStrength x level, logic/picture/grain.h), applied at the merge, not here.
    // False and sd = 0 (merge off, exact passthrough) before the shot's table exists (its 4th triplet, frames 21-23, + worker time),
    // for any other shot, when the clip abstained, and (P513) when every level is 0 (clean).
    bool Levels(uint64_t shot, double sd[6]) { std::lock_guard l(mu_); return LevelsOf(lvShot_, lvOk_ ? lvSd_ : nullptr, shot, sd); }
    static bool LevelsOf(uint64_t have, const double* lv, uint64_t shot, double sd[6])
    {
        const bool ok = lv && have == shot && shot != 0;
        for (int b = 0; b < 6; ++b) sd[b] = ok ? lv[b] : 0.0;
        return ok;
    }
    // the published snapshot of a result: false (levels unusable, all 0) on clip abstain; P513: also false when every level is 0
    // (a clean clip publishes nothing; the merge stays on its exact passthrough either way)
    static bool Publishable(const ref::Result& r, double sd[6])
    {
        bool any = false; for (int b = 0; b < 6; ++b) any = any || r.b[b].levelOut > 0;
        const bool ok = r.clip != "abstain" && any;
        for (int b = 0; b < 6; ++b) sd[b] = ok ? r.b[b].levelOut : 0.0;
        return ok;
    }
    static const char* PublishWord(const ref::Result& r, bool ok) { return ok ? "published" : r.clip == "abstain" ? "not published (clip abstain)" : "not published (clean: every level 0)"; }

private:
    struct Raw { uint64_t shot; int triplet; const uint8_t* data; size_t pitch; Sample fmt; std::atomic<int>* released; std::vector<uint8_t> own;
                 std::shared_ptr<TripFlows> flows; std::chrono::steady_clock::time_point shotStart; int sdW = 0, sdH = 0; };   // P833g: sdW > 0 = an SD raw triplet
    struct Trip { uint64_t shot; int triplet; std::vector<ref::fe::Img> slot[kSlots]; int next = 0; std::shared_ptr<TripFlows> flows; std::chrono::steady_clock::time_point shotStart{};
                  bool sd = false; };   // P826g: an SD triplet (slot[s] = one W x H picture)
    std::chrono::steady_clock::time_point shotStart_{}; std::atomic<int> gpuTiles_{0}, cpuTiles_{0}; bool firstTimed_ = false;   // P520 (worker thread; counters also helpers)
    ref::fe::Unit TileUnit(Trip& t, int j)   // P520: the GPU flows when the tile has them, else the CPU phasecorr + align (the default)
    {
        if (t.flows && size_t(j) < t.flows->size() && (*t.flows)[size_t(j)].ok) {
            TileFlows& f = (*t.flows)[size_t(j)]; gpuTiles_.fetch_add(1);
            return ref::fe::frontUnitFlows(t.slot[1][j], t.slot[0][j], t.slot[2][j], f.seed, f.gap, f.fl, false);
        }
        cpuTiles_.fetch_add(1);
        return ref::fe::frontUnit(t.slot[1][j], t.slot[0][j], t.slot[2][j], false);
    }
    void ShotStartOf(const Trip& t) { shotStart_ = t.shotStart; firstTimed_ = false; gpuTiles_.store(0); cpuTiles_.store(0); }
    // P520: one line per table (the first, early or final, and the final) when the shot start is known: seconds since it, the tiles on GPU / CPU
    // flows, and FNV-1a over the block list's bytes (pb, fm, ge, lvl, t, j per block) so two runs compare bit for bit
    void TimeLine(const char* what, bool pub)
    {
        if (shotStart_ == std::chrono::steady_clock::time_point{}) return;
        uint32_t h = 2166136261u;
        for (const ref::Block& b : blocks_) { h = Fnv1a(reinterpret_cast<const uint8_t*>(&b.pb), 8, h); h = Fnv1a(reinterpret_cast<const uint8_t*>(&b.fm), 4, h);
            h = Fnv1a(reinterpret_cast<const uint8_t*>(&b.ge), 8, h); h = Fnv1a(reinterpret_cast<const uint8_t*>(&b.lvl), 8, h);
            h = Fnv1a(reinterpret_cast<const uint8_t*>(&b.t), 8, h); h = Fnv1a(reinterpret_cast<const uint8_t*>(&b.j), 8, h); }
        log_(std::format("TEST ONLY grain meter: shot {} {} table ({} triplet(s)) {:.3f} s after the shot start, levels {}; tiles on GPU flows {} CPU {}; {} blocks fnv {:08x}",
                         shot_, what, trips_, std::chrono::duration<double>(std::chrono::steady_clock::now() - shotStart_).count(), pub ? "published" : "not published",
                         gpuTiles_.load(), cpuTiles_.load(), blocks_.size(), h));
    }
    Log log_;
    std::function<void()> onStart_; int threads_ = 1; std::atomic<bool> abort_{false};   // P506
    std::vector<EarlyTable> early_; bool keepBlocks_ = false; std::vector<std::pair<uint64_t, std::vector<ref::Block>>> shotBlocks_;   // P506 tests (under mu_)
    std::chrono::steady_clock::time_point shotT0_{};   // P506: the shot's first tile (worker thread only)
    std::mutex mu_; std::condition_variable cv_, done_;
    std::deque<Raw> raw_; std::deque<Trip> work_;
    struct Blk { uint64_t shot; int triplet; std::vector<ref::Block> b; std::chrono::steady_clock::time_point shotStart; bool sd = false; };
    std::deque<Blk> blk_;   // P728g TEST ONLY (meter (c)): derived block lists
    void Blocks(Blk& k)   // P728g: one derived triplet, the same shot bookkeeping as Unit / Triplet
    {
        if (k.shot != shot_) { CloseShot(); shot_ = k.shot; }
        if (trips_ == 0 && blocks_.empty()) { shotT0_ = std::chrono::steady_clock::now(); shotStart_ = k.shotStart; firstTimed_ = false; gpuTiles_.store(0); cpuTiles_.store(0); }
        for (ref::Block& b : k.b) { b.t = int64_t(k.sd ? SdCentre(k.triplet) : kCentre[k.triplet]); blocks_.push_back(b); }
        TripletDone(k.triplet, k.sd);
    }
    bool stop_ = false, drain_ = false; int inFlight_ = 0;   // P502: triplets submitted and not yet fully measured
    uint64_t shot_ = 0; std::vector<ref::Block> blocks_; int trips_ = 0;
    std::vector<std::pair<uint64_t, ref::Result>> results_;
    uint64_t lvShot_ = 0; bool lvOk_ = false; double lvSd_[6] = {};   // P499: the newest shot's levels (under mu_)
    std::thread th_;   // last: starts after the members above exist

    // P833g (SD R3a): the SD staging read: codes per slot (NV12 << 2, P010 >> 6, U16 as is), the active rect over the triplet (judgedec temporal max,
    // 10-bit thresholds, even corners; a whole-dark triplet = the full picture), each slot cropped to it; FNV-1a per slot over the full slot's raw bytes.
    Trip ConvertSd(const Raw& r)
    {
        Trip t{r.shot, r.triplet, {}, 0, {}, r.shotStart, true};
        const int W = r.sdW, H = r.sdH; const size_t bpp = r.fmt == Sample::NV12 ? 1 : 2;
        std::vector<uint16_t> codes[kSlots]; const uint16_t* planes[kSlots]; std::string sums;
        for (int s = 0; s < kSlots; ++s) {
            codes[s].resize(size_t(W) * H); uint32_t h = 2166136261u;
            for (int y = 0; y < H; ++y) {
                const uint8_t* p = r.data + (size_t(SdSlotRow(s, H)) + y) * r.pitch;
                h = Fnv1a(p, size_t(W) * bpp, h);
                uint16_t* o = codes[s].data() + size_t(y) * W;
                for (int x = 0; x < W; ++x) {
                    if (bpp == 1) o[x] = uint16_t(uint32_t(p[x]) << 2);
                    else { const uint16_t u = uint16_t(p[2 * x] | (p[2 * x + 1] << 8)); o[x] = uint16_t(r.fmt == Sample::P010 ? u >> 6 : u); }
                }
            }
            planes[s] = codes[s].data();
            sums += std::format(" {:08x}", h);
        }
        if (r.released) r.released->store(1, std::memory_order_release);
        Rect a = ActiveRect(planes, kSlots, W, H, size_t(W), 10, true);
        if (a.y1 <= a.y0 || a.x1 <= a.x0) a = Rect{ 0, H, 0, W, true, false };   // a 1-row/col rect rounded away: the full picture (frontUnitSd: < 208 px = no blocks)
        for (int s = 0; s < kSlots; ++s) {
            ref::fe::Img im; im.H = a.y1 - a.y0; im.W = a.x1 - a.x0; im.v.resize(size_t(im.H) * im.W);
            for (int y = 0; y < im.H; ++y) { const uint16_t* p = codes[s].data() + size_t(a.y0 + y) * W + a.x0; float* o = im.v.data() + size_t(y) * im.W;
                for (int x = 0; x < im.W; ++x) o[x] = float(p[x]); }
            t.slot[s].push_back(std::move(im));
        }
        log_(std::format("TEST ONLY grain meter: shot {} SD triplet {} (frames {}-{} since the shot start) taken by the worker; {}x{}, active rows {}:{} cols {}:{}{}; luma FNV-1a per slot (full picture):{}",
                         r.shot, r.triplet, SdCentre(r.triplet) - 1, SdCentre(r.triplet) + 1, W, H, a.y0, a.y1, a.x0, a.x1, a.dark ? " (dark: full picture)" : a.bars ? " (bars)" : "", sums));
        return t;
    }
    Trip Convert(const Raw& r)
    {
        Trip t{r.shot, r.triplet, {}, 0, r.flows, r.shotStart};
        const size_t bpp = r.fmt == Sample::NV12 ? 1 : 2;
        std::string sums;
        for (int s = 0; s < kSlots; ++s) {
            sums += s ? " |" : "";
            t.slot[s].resize(kTiles);
            for (int j = 0; j < kTiles; ++j) {
                ref::fe::Img& im = t.slot[s][j]; im.H = im.W = kTile; im.v.resize(size_t(kTile) * kTile);
                const size_t y0 = size_t(s) * 2048 + size_t(j / kGrid) * kTile, x0 = size_t(j % kGrid) * kTile * bpp;
                uint32_t h = 2166136261u;
                for (int y = 0; y < kTile; ++y) {
                    const uint8_t* p = r.data + (y0 + y) * r.pitch + x0;
                    h = Fnv1a(p, size_t(kTile) * bpp, h);
                    float* o = im.v.data() + size_t(y) * kTile;
                    for (int x = 0; x < kTile; ++x) {
                        if (bpp == 1) o[x] = float(uint32_t(p[x]) << 2);
                        else { const uint16_t u = uint16_t(p[2 * x] | (p[2 * x + 1] << 8)); o[x] = float(r.fmt == Sample::P010 ? u >> 6 : u); }
                    }
                }
                sums += std::format(" {:08x}", h);
            }
        }
        if (r.released) r.released->store(1, std::memory_order_release);
        log_(std::format("TEST ONLY grain meter: shot {} triplet {} (frames {}-{} since the shot start) taken by the worker; luma FNV-1a per tile, slots |:{}",
                         r.shot, r.triplet, kCentre[r.triplet] - 1, kCentre[r.triplet] + 1, sums));
        return t;
    }
    double ShotSeconds() const { return std::chrono::duration<double>(std::chrono::steady_clock::now() - shotT0_).count(); }
    void CloseShot()
    {
        if (trips_ == 0) return;
        const ref::Result res = ref::meter(blocks_, kKhp, true);
        double sdTmp[6]; const bool pub = Publishable(res, sdTmp);
        log_(std::format("TEST ONLY grain meter: shot {} measured ({} triplet(s), {} flat blocks, rule G3, levels {}){}", shot_, trips_, blocks_.size(), PublishWord(res, pub), FormatResult(res)));
        if (const char* tce = std::getenv("PUSHMPC_TEST_GRAIN_METER_TILE_COUNTS"); tce && std::strcmp(tce, "1") == 0)   // P790g TEST ONLY: per band, flat blocks per tile 0..15
            for (int m = 0; m < ref::NB; ++m) { std::string l; for (int q = 0; q < 16; ++q) l += std::format(" {}", res.b[m].tc[q]);
                log_(std::format("TEST ONLY grain meter tile counts (P790g): shot {} band {} n {} tiles>=5 {}:{}", shot_, ref::NAMES[m], res.b[m].n, res.b[m].nTiles5, l)); }
        log_(std::format("TEST ONLY grain meter: shot {} table after {:.1f} s of worker time since its first tile ({} tile thread(s), front end {})", shot_, ShotSeconds(), threads_, ref::fe::FastPathName()));
        if (!firstTimed_) { firstTimed_ = true; TimeLine("first", pub); }
        TimeLine("final", pub);
        { std::lock_guard l(mu_); results_.emplace_back(shot_, res); lvShot_ = shot_; lvOk_ = Publishable(res, lvSd_); if (keepBlocks_) shotBlocks_.emplace_back(shot_, blocks_); }
        blocks_.clear(); trips_ = 0; sdDecided_ = false;
    }
    // P506: a triplet's 16 tiles are done: the 4th closes the shot (unchanged); from the 3rd measured triplet on, rule A can decide (nTrip >= 3):
    // the levels so far are published as soon as the clip is not abstain (the 4th refines them); nothing is published while it abstains
    // P826g SD (P793g schedule): the table is read and logged after EVERY SD triplet from the 3rd; only the FIRST decided one (clip not abstain)
    // publishes (when Publishable); later early reads do not re-publish; the 14th triplet (or a newer shot / Drain) closes and re-publishes the final.
    bool sdDecided_ = false;   // P826g: the open SD shot's first decided early table was seen (worker thread)
    void TripletDone(int triplet, bool sd = false)
    {
        ++trips_;
        if (triplet == (sd ? kSdTriplets : kTriplets) - 1) { CloseShot(); return; }
        if (trips_ < 3) return;
        const ref::Result res = ref::meter(blocks_, kKhp, true);
        double sdTmp[6]; const bool pub = Publishable(res, sdTmp);   // P513: the same rule as the final table (abstain or every level 0 -> nothing)
        log_(std::format("TEST ONLY grain meter: shot {} early levels ({} triplet(s), {} flat blocks, rule G3, {:.1f} s since its first tile, {} tile thread(s)): {}{}", shot_, trips_,
                         blocks_.size(), ShotSeconds(), threads_, sd && sdDecided_ ? "read only (SD: the first decided table stays published)" : PublishWord(res, pub), FormatResult(res)));
        if (!firstTimed_) { firstTimed_ = true; TimeLine("first", pub); }
        std::lock_guard l(mu_); early_.push_back({shot_, trips_, res});
        if (sd) { if (sdDecided_ || res.clip == "abstain") return; sdDecided_ = true; }
        if (pub) { lvShot_ = shot_; lvOk_ = Publishable(res, lvSd_); }
    }
    // P826g: an SD triplet = one unit (the whole active picture; CPU seed + align), blocks labelled by their 2x2 cell, t = SdCentre(triplet)
    void SdUnit(Trip& t)
    {
        std::vector<int64_t> jj; const ref::fe::Unit u = ref::fe::frontUnitSd(t.slot[1][0], t.slot[0][0], t.slot[2][0], jj); cpuTiles_.fetch_add(1);
        for (size_t i = 0; i < u.fb.size(); ++i) blocks_.push_back({u.pb[i], u.fm[i], u.ge[i], u.lvl[i], int64_t(SdCentre(t.triplet)), jj[i]});
        t.next = kTiles; TripletDone(t.triplet, true);
    }
    void Unit(Trip& t)   // one tile of the triplet: centre slot 1, neighbours slots 0 and 2
    {
        if (t.shot != shot_) { CloseShot(); shot_ = t.shot; }
        if (trips_ == 0 && t.next == 0 && blocks_.empty()) { shotT0_ = std::chrono::steady_clock::now(); ShotStartOf(t); }
        if (t.sd) { SdUnit(t); return; }
        const int j = t.next;
        const ref::fe::Unit u = TileUnit(t, j);
        for (size_t i = 0; i < u.fb.size(); ++i) blocks_.push_back({u.pb[i], u.fm[i], u.ge[i], u.lvl[i], int64_t(kCentre[t.triplet]), int64_t(j)});
        if (++t.next == kTiles) TripletDone(t.triplet);
    }
    // P506 (threads > 1): the whole triplet on threads_ threads (this one + threads_ - 1 helpers spawned for it and joined; no pool). Each tile's
    // blocks go to its own buffer; after the join they are appended in tile order, so the shot's block list (and its table) is bit-exact to 1 thread.
    // Called without mu_; the helpers stop between tiles on close (abort_). False when stopped (the triplet's blocks are dropped).
    bool Triplet(Trip& t)
    {
        if (t.shot != shot_) { CloseShot(); shot_ = t.shot; }
        if (trips_ == 0 && blocks_.empty()) { shotT0_ = std::chrono::steady_clock::now(); ShotStartOf(t); }
        if (t.sd) { if (abort_.load()) return false; SdUnit(t); return true; }   // P826g: one unit, no helper threads
        std::vector<std::vector<ref::Block>> per(kTiles); std::atomic<int> next{0}, done{0};
        auto body = [&] {
            for (int j; !abort_.load() && (j = next.fetch_add(1)) < kTiles;) {
                const ref::fe::Unit u = TileUnit(t, j);
                for (size_t i = 0; i < u.fb.size(); ++i) per[j].push_back({u.pb[i], u.fm[i], u.ge[i], u.lvl[i], int64_t(kCentre[t.triplet]), int64_t(j)});
                done.fetch_add(1);
            }
        };
        std::vector<std::thread> helpers;
        for (int h = 1; h < std::min(threads_, kTiles); ++h) helpers.emplace_back([&] { if (onStart_) onStart_(); body(); });
        body();
        for (auto& h : helpers) h.join();
        t.next = done.load();
        if (t.next != kTiles) return false;
        for (int j = 0; j < kTiles; ++j) blocks_.insert(blocks_.end(), per[j].begin(), per[j].end());
        TripletDone(t.triplet);
        return true;
    }
    void Run()
    {
        std::unique_lock l(mu_);
        for (;;) {
            cv_.wait(l, [this] { return stop_ || drain_ || !raw_.empty() || !work_.empty() || !blk_.empty(); });
            if (stop_) return;
            if (!blk_.empty()) {   // P728g: a derived triplet (meter (c)); before the drain branch, so a drain closes the shot after it
                Blk k = std::move(blk_.front()); blk_.pop_front();
                l.unlock(); Blocks(k); l.lock();
                if (inFlight_ > 0) --inFlight_; done_.notify_all();
                continue;
            }
            if (!raw_.empty()) {   // read the caller's buffer first, so it is released before any meter maths
                Raw r = std::move(raw_.front()); raw_.pop_front();
                l.unlock(); Trip t = r.sdW > 0 ? ConvertSd(r) : Convert(r); l.lock();   // P833g: SD raw triplets read apart (tile Convert unchanged)
                work_.push_back(std::move(t));
                continue;
            }
            if (!work_.empty()) {
                Trip* t = &work_.front();
                if (threads_ > 1) {   // P506: the whole triplet at once
                    l.unlock(); const bool ok = Triplet(*t); l.lock();
                    if (!ok) continue;   // stopped: stop_ is set, the loop returns
                    work_.pop_front(); if (inFlight_ > 0) --inFlight_; done_.notify_all();
                    continue;
                }
                l.unlock(); Unit(*t); l.lock();
                if (t->next == kTiles) { work_.pop_front(); if (inFlight_ > 0) --inFlight_; done_.notify_all(); }
                continue;
            }
            if (drain_) { l.unlock(); CloseShot(); l.lock(); drain_ = false; done_.notify_all(); }
        }
    }
};

// P723g TEST ONLY (R7b, PUSHMPC_TEST_GRAIN_METER_C=1): meter (c)'s host derivation from the GPU block table (shaders/grain_meter.hlsl record:
// 6400 x 11 doubles gx1 gy1 gx2 gy2 sp se sl f0y f0x f1y f1x, tile-major, 400 blocks a tile) the way meter_c.front / frontRest do it:
// em = max of hypot over the two largest squared gradients, per tile flat = em <= numpy 40th percentile of the tile's 400 em,
// pb / ge / lvl = sum / 256, fm = max over the 4 flow means (float of sum / 256) of |m - nearbyint(m)|.
struct McDerived { double em[6400]; uint8_t flat[6400]; float fm[6400]; double pb[6400], ge[6400], lvl[6400]; double thr[16]; int nflat = 0; };
inline void McDerive(const double* rec, McDerived& d)
{
    d.nflat = 0;
    for (int j = 0; j < 16; ++j) {
        std::vector<double> e(400);
        for (int b = 0; b < 400; ++b) { const double* r = rec + size_t(j * 400 + b) * 11; e[b] = std::max(std::hypot(r[0], r[1]), std::hypot(r[2], r[3])); d.em[j * 400 + b] = e[b]; }
        d.thr[j] = ref::fe::nppct(e, 40);
        for (int b = 0; b < 400; ++b) { const int i = j * 400 + b; const double* r = rec + size_t(i) * 11; d.flat[i] = d.em[i] <= d.thr[j] ? 1 : 0; d.nflat += d.flat[i];
            d.pb[i] = r[4] / 256.0; d.ge[i] = r[5] / 256.0; d.lvl[i] = r[6] / 256.0;
            float f = 0; for (int q = 0; q < 4; ++q) { float m = (float)(r[7 + q] / 256.0); f = std::max(f, std::fabs(m - std::nearbyint(m))); } d.fm[i] = f; }
    }
}
// FNV-1a over the derived flat blocks (index, pb, fm, ge, lvl in block order), for ring vs blocking-read checks
inline uint32_t McFnv(const McDerived& d)
{
    uint32_t h = 2166136261u;
    for (int i = 0; i < 6400; ++i) { if (!d.flat[i]) continue; h = Fnv1a(reinterpret_cast<const uint8_t*>(&i), 4, h); h = Fnv1a(reinterpret_cast<const uint8_t*>(&d.pb[i]), 8, h);
        h = Fnv1a(reinterpret_cast<const uint8_t*>(&d.fm[i]), 4, h); h = Fnv1a(reinterpret_cast<const uint8_t*>(&d.ge[i]), 8, h); h = Fnv1a(reinterpret_cast<const uint8_t*>(&d.lvl[i]), 8, h); }
    return h;
}

}   // namespace pushmpc::grainmeter
