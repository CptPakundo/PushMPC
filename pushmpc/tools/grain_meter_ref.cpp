// Grain meter reference (CPU, standalone): the back end of the per-brightness-band grain meter.
// Input: per-block arrays (pb lag product, fm fractional flow, ge texture, lvl block luma in 10-bit codes, t triplet, j tile)
// as raw little-endian binaries pb/ge/lvl f64, fm f32, t/j i64, plus n.txt (block count) and khp.txt (HP-filter gain).
// Implements: motion gate fm <= 0.20, rule G3 (ge <= 17 or fm <= 0.10), fixed luma bands, rule A (decidable iff n >= 20,
// triplets >= 3, >= 2 tiles with >= 5 blocks), cluster bootstrap over (triplet, tile) clusters (R 4000, fixed seed),
// floor 1.5 code, sparse bands inherit the nearest decided band (distance tie -> lower level), clip state.
// Pixel front end (--align, --front): phasecorr seed, REG16 align, warp_bic, flat mask, per-block pb / fm / ge / lvl from a tile dump.
// Usage: grain_meter_ref --selftest | <dir> <none|G3> | --align ... | --front <tiles-u16.raw> <outdir> <t,t,..> | --merge <dir> <tag> (remover: wmerge + REG16 flow)        Exit 0 = ok.
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace {
constexpr int NB = 6;
constexpr double E[NB + 1] = {64, 192, 320, 448, 576, 704, 940.01};
const char* NAMES[NB] = {"64-192", "192-320", "320-448", "448-576", "576-704", "704-940"};
constexpr int R = 4000;
constexpr uint64_t SEED = 3450;
constexpr double FLOOR = 1.5;

struct Block { double pb; float fm; double ge, lvl; int64_t t, j; };
struct Band {
    int n = 0, nTrip = 0, nTiles5 = 0; bool decidable = false;
    double sigma = NAN, ciLo = NAN, ciHi = NAN, level = 0, levelOut = 0, nanShare = 0;
    std::string state, stateOut;
};
struct Result { Band b[NB]; std::string clip; int gated = 0, ruleDrops = 0, clippedLo = 0, clippedHi = 0; };

double ss(double c, double khp) { return (c > 0 ? 1.0 : (c < 0 ? -1.0 : 0.0)) * std::sqrt(std::fabs(c) / khp); }

int bandOf(double lvl)   // numpy: clip(searchsorted(E, lvl, 'right') - 1, 0, NB - 1)
{
    int i = int(std::upper_bound(E, E + NB + 1, lvl) - E) - 1;
    return std::clamp(i, 0, NB - 1);
}

double pct(std::vector<double> v, double q)   // numpy linear percentile, NaN ignored
{
    v.erase(std::remove_if(v.begin(), v.end(), [](double x) { return std::isnan(x); }), v.end());
    if (v.empty()) return NAN;
    std::sort(v.begin(), v.end());
    double pos = q / 100.0 * double(v.size() - 1); size_t lo = size_t(std::floor(pos)); size_t hi = std::min(lo + 1, v.size() - 1);
    return v[lo] + (pos - double(lo)) * (v[hi] - v[lo]);
}

Result meter(const std::vector<Block>& all, double khp, bool g3)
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

void print(const Result& r)
{
    for (int m = 0; m < NB; ++m) {
        const Band& e = r.b[m];
        std::printf("BAND\t%s\t%d\t%d\t%d\t%d\t%.10f\t%.10f\t%.10f\t%s\t%s\t%.10f\t%.4f\n", NAMES[m], e.n, e.nTrip, e.nTiles5, int(e.decidable),
                    e.sigma, e.ciLo, e.ciHi, e.state.empty() ? "-" : e.state.c_str(), e.stateOut.c_str(), e.levelOut, e.nanShare);
    }
    std::printf("CLIP\t%s\nLIMITS\tgated %d\trule_drops %d\tclipped_lo %d\tclipped_hi %d\n", r.clip.c_str(), r.gated, r.ruleDrops, r.clippedLo, r.clippedHi);
}

int selftest()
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
}

// ---- Pixel front end, part 1: align (m0c.seeded 'REG16' -> m0b.reg_align S 8, RC 8, 4 levels, lam 1; RF explicit per caller:
// meter RF 8 as p127.align, remover RF 4 as the tuned Python remover, notes-p100 m0.py) and warp_bic.
// Mirrors the Python dtypes; tile costs are summed in double and stored as float32 (robust, not bit-identical to numpy's order).
namespace fe {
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
Img gauss2(const Img& f, double sg)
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
Img bmean2(const Img& a)
{
    Img o{a.H / 2, a.W / 2, {}}; o.v.resize((size_t)o.H * o.W);
    for (int y = 0; y < o.H; ++y) for (int x = 0; x < o.W; ++x)
        o.v[(size_t)y * o.W + x] = (((a.at(2 * y, 2 * x) + a.at(2 * y, 2 * x + 1)) + a.at(2 * y + 1, 2 * x)) + a.at(2 * y + 1, 2 * x + 1)) / 4.0f;
    return o;
}
Fld interp(const Fld& F, const std::vector<float>& ys, const std::vector<float>& xs, int S)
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
Fld pix(const Fld& F, int H, int W, int S)
{
    std::vector<float> ys(H), xs(W); for (int i = 0; i < H; ++i) ys[i] = (float)i; for (int i = 0; i < W; ++i) xs[i] = (float)i; return interp(F, ys, xs, S);
}
std::vector<double> warp_bil(const Img& im, const Fld& pf)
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
Img warp_bic(const Img& im, const std::vector<float>& vy, const std::vector<float>& vx)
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
Fld para(const Srch& s)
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
Fld med3(const Fld& F)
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
std::pair<std::vector<float>, std::vector<float>> align(const Img& Yt, const Img& Yn0, int sy0, int sx0, int RC, int RF, std::vector<Rec>& rec, std::vector<double>* edgeShare = nullptr)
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
        Fld bestF; std::vector<float> bestc; std::vector<uint8_t> bestE;
        for (auto& P : cands) {
            Fld pf = pix(P, H, W, S); std::vector<double> Wn = warp_bil(Ln[l], pf); Srch s = search(Lt[l], Wn, R, S, lm, 0.98); log(s);
            Fld Fc = P; for (size_t i = 0; i < Fc.v.size(); ++i) Fc.v[i] = P.v[i] + s.d.v[i];
            if (l == 0) { Fld p = para(s); for (size_t i = 0; i < Fc.v.size(); ++i) Fc.v[i] = Fc.v[i] + p.v[i]; }
            if (bestc.empty()) { bestc = s.bc; bestF = Fc; bestE = s.edge; }
            else for (size_t t = 0; t < bestc.size(); ++t) if (s.bc[t] < bestc[t]) { bestc[t] = s.bc[t]; bestF.v[2 * t] = Fc.v[2 * t]; bestF.v[2 * t + 1] = Fc.v[2 * t + 1]; bestE[t] = s.edge[t]; }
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
        Img Wn = warp_bic(Ln[0], vy, vx); Srch s = search(Lt[0], Wn.v, 1, S, 0.0, 1.0); log(s); Fld p = para(s);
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
std::pair<int, int> phasecorr(const Img& A, const Img& Bm, double* gap = nullptr)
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
// np.gradient (edge_order 1, unit spacing) along y and x; T = float (float32 input) or double.
template <class T> void gradient(const std::vector<T>& f, int H, int W, std::vector<T>& gy, std::vector<T>& gx)
{
    gy.assign((size_t)H * W, 0); gx.assign((size_t)H * W, 0); auto F = [&](int y, int x) { return f[(size_t)y * W + x]; };
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) { size_t p = (size_t)y * W + x;
        gy[p] = y == 0 ? (T)(F(1, x) - F(0, x)) : (y == H - 1 ? (T)(F(H - 1, x) - F(H - 2, x)) : (T)((T)(F(y + 1, x) - F(y - 1, x)) / (T)2));
        gx[p] = x == 0 ? (T)(F(y, 1) - F(y, 0)) : (x == W - 1 ? (T)(F(y, W - 1) - F(y, W - 2)) : (T)((T)(F(y, x + 1) - F(y, x - 1)) / (T)2)); }
}
Img hpf(const Img& x) { Img g = gauss2(x, 2.0), o{x.H, x.W, std::vector<float>(x.v.size())}; for (size_t i = 0; i < o.v.size(); ++i) o.v[i] = x.v[i] - g.v[i]; return o; }
std::vector<double> sobel(const Img& A)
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
              std::vector<float> fl[2][2]; Img W[2], Avg; std::vector<double> S; Img hpG; };
Unit frontUnit(const Img& G, const Img& N0, const Img& N1, bool full)
{
    const int B = 16, EV = 96, H = G.H, Wd = G.W; Unit u; const Img* N[2] = {&N0, &N1};
    for (int k = 0; k < 2; ++k) {
        auto s = phasecorr(G, *N[k], &u.pcgap[k]); u.seed[k][0] = s.first; u.seed[k][1] = s.second; std::vector<Rec> rec; std::vector<double> es;
        auto fl = align(G, *N[k], s.first, s.second, kMeterRC, kMeterRF, rec, &es); for (double e : es) u.edgeMax = std::max(u.edgeMax, e);
        u.fl[k][0] = fl.first; u.fl[k][1] = fl.second; u.W[k] = warp_bic(*N[k], fl.first, fl.second); }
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
// --front <tiles-u16.raw> <outdir> <t,t,..>: frames per tiles.json of P359 (slots: CS-1, CS, CS+1 for CS 4, 10, 16, 22). One file unit-t<t>-j<j>.bin per unit;
// full arrays for (4,0) and (10,5). Layout (LE): i32 t, j, seed00, seed01, seed10, seed11, n, nbl; f64 pcgap0, pcgap1, edgeMax; f64 em[nbl]; i32 fb[n]; f32 fm[n];
// f64 pb[n], ge[n], lvl[n]; f32 flows fl0y, fl0x, fl1y, fl1x on the 8-px grid (64x64 each).
int frontMode(char** a)
{
    const int T = 512, CS[4] = {4, 10, 16, 22}; std::string raw = a[0], out = std::string(a[1]) + "/"; std::vector<int> ts; { std::string s = a[2]; size_t p = 0; while (p < s.size()) { ts.push_back(std::atoi(s.c_str() + p)); p = s.find(',', p); if (p == std::string::npos) break; ++p; } }
    auto load = [&](int slot, int j) { Img im{T, T, std::vector<float>((size_t)T * T)}; std::ifstream f(raw, std::ios::binary); std::vector<uint16_t> u((size_t)T * T);
        f.seekg((std::streamoff)(((size_t)slot * 16 + j) * T * T * 2)); f.read((char*)u.data(), (std::streamsize)(u.size() * 2)); if (!f) { std::fprintf(stderr, "read failed\n"); std::exit(2); }
        for (size_t i = 0; i < u.size(); ++i) im.v[i] = (float)u[i]; return im; };
    {   // instrument self-test: gauss2 sg 1.5 / 2.0 delta sum + symmetry; phasecorr known answer (undo of shift_int (8, -12)) and identity
        int bad = 0; for (double sg : {1.5, 2.0}) { Img d{41, 41, std::vector<float>(41 * 41, 0.0f)}; d.v[20 * 41 + 20] = 1; Img gd = gauss2(d, sg); double s = 0; int asym = 0;
            for (int y = 0; y < 41; ++y) for (int x = 0; x < 41; ++x) { s += gd.at(y, x); asym += gd.at(y, x) != gd.at(40 - y, 40 - x); }
            std::printf("SELFTEST\tgauss2_sg%.1f_delta_sum %.9f\tasym %d\n", sg, s, asym); bad += asym != 0 || std::fabs(s - 1) > 1e-5; }
        Img A = load(4, 0), Bs = A; for (int y = 0; y < T; ++y) for (int x = 0; x < T; ++x) Bs.v[(size_t)y * T + x] = A.at(clampi(y + 8, 0, T - 1), clampi(x - 12, 0, T - 1));
        auto k = phasecorr(A, Bs), z = phasecorr(A, A); std::printf("SELFTEST\tphasecorr_known %d %d (want -8 12)\tidentity %d %d\n", k.first, k.second, z.first, z.second);
        bad += !(k.first == -8 && k.second == 12 && z.first == 0 && z.second == 0); if (bad) return 1; }
    for (int t : ts) { int ci = -1; for (int c = 0; c < 4; ++c) if (CS[c] == t) ci = c; if (ci < 0) return 2;
        for (int j = 0; j < 16; ++j) {
            Img G = load(3 * ci + 1, j), N0 = load(3 * ci, j), N1 = load(3 * ci + 2, j); bool full = (t == 4 && j == 0) || (t == 10 && j == 5);
            Unit u = frontUnit(G, N0, N1, full); std::ofstream f(out + "unit-t" + std::to_string(t) + "-j" + std::to_string(j) + ".bin", std::ios::binary);
            int32_t h[8] = {t, j, u.seed[0][0], u.seed[0][1], u.seed[1][0], u.seed[1][1], (int32_t)u.fb.size(), (int32_t)u.em.size()}; f.write((char*)h, 32);
            double d3[3] = {u.pcgap[0], u.pcgap[1], u.edgeMax}; f.write((char*)d3, 24); f.write((char*)u.em.data(), (std::streamsize)(u.em.size() * 8));
            f.write((char*)u.fb.data(), (std::streamsize)(u.fb.size() * 4)); f.write((char*)u.fm.data(), (std::streamsize)(u.fm.size() * 4));
            for (auto* v : {&u.pb, &u.ge, &u.lvl}) f.write((char*)v->data(), (std::streamsize)(v->size() * 8));
            for (int k = 0; k < 4; ++k) { std::vector<float> s; for (int y = 0; y < T; y += 8) for (int x = 0; x < T; x += 8) s.push_back(u.fl[k / 2][k % 2][(size_t)y * T + x]); f.write((char*)s.data(), (std::streamsize)(s.size() * 4)); }
            if (full) { std::string p = out + "full-t" + std::to_string(t) + "-j" + std::to_string(j);
                std::ofstream(p + ".avg.bin", std::ios::binary).write((char*)u.Avg.v.data(), (std::streamsize)(u.Avg.v.size() * 4));
                std::ofstream(p + ".w0.bin", std::ios::binary).write((char*)u.W[0].v.data(), (std::streamsize)(u.W[0].v.size() * 4));
                std::ofstream(p + ".w1.bin", std::ios::binary).write((char*)u.W[1].v.data(), (std::streamsize)(u.W[1].v.size() * 4));
                std::ofstream(p + ".s.bin", std::ios::binary).write((char*)u.S.data(), (std::streamsize)(u.S.size() * 8));
                std::ofstream(p + ".hpg.bin", std::ios::binary).write((char*)u.hpG.v.data(), (std::streamsize)(u.hpG.v.size() * 4)); }
            std::printf("UNIT\t%d\t%d\tn %zu\tseeds %d %d %d %d\tedge %.2f\n", t, j, u.fb.size(), u.seed[0][0], u.seed[0][1], u.seed[1][0], u.seed[1][1], u.edgeMax); std::fflush(stdout); } }
    return 0;
}
// ---- Remover reference (m1rb.wmerge, 3-frame residual-weighted merge) + compose per luma band (p356 / p360). float32 like numpy.
struct Wm { Img o; std::vector<Img> w; };
Wm wmerge(const Img& Gt, const std::vector<const Img*>& Ws, double sD)
{
    const double K = 3.0; size_t N = Gt.v.size(); Wm m; m.o = Gt; std::vector<float> den(N, 1.0f);
    float s2 = (float)(sD * sD), v = (float)(sD * sD / 2), ks = (float)(K * sD);
    for (const Img* W : Ws) {
        Img w{Gt.H, Gt.W, std::vector<float>(N, 0.0f)};
        if (sD > 0) {
            Img d{Gt.H, Gt.W, std::vector<float>(N)}; for (size_t i = 0; i < N; ++i) d.v[i] = W->v[i] - Gt.v[i];
            Img r = gauss2(d, 1.0), rr{Gt.H, Gt.W, std::vector<float>(N)}; for (size_t i = 0; i < N; ++i) rr.v[i] = r.v[i] * r.v[i];
            Img e = gauss2(rr, 2.0);
            for (size_t i = 0; i < N; ++i) { float b2 = std::max(0.0f, e.v[i] - s2); float wi = v / (v + b2); if (!(std::fabs(r.v[i]) <= ks)) wi = wi * 0.0f; w.v[i] = wi; }
        }
        for (size_t i = 0; i < N; ++i) { m.o.v[i] = m.o.v[i] + w.v[i] * W->v[i]; den[i] = den[i] + w.v[i]; }
        m.w.push_back(std::move(w));
    }
    for (size_t i = 0; i < N; ++i) m.o.v[i] = m.o.v[i] / den[i];
    return m;
}
// compose: band = digitize(g2(Gt,1), edges); one wmerge per distinct sD. rej = rejected px share (%) of inner x band px over both Ws.
Img compose(const Img& Gt, const std::vector<const Img*>& Ws, const std::vector<double>& sDs, int EV, double& rejPct, double& wMean)
{
    const float E[5] = {192, 320, 448, 576, 704}; const double K = 3.0; size_t N = Gt.v.size(); int H = Gt.H, W = Gt.W;
    Img g = gauss2(Gt, 1.0); std::vector<int> idx(N); for (size_t i = 0; i < N; ++i) { int b = 0; while (b < 5 && g.v[i] >= E[b]) ++b; idx[i] = b; }
    std::vector<Img> R; for (const Img* Wp : Ws) { Img d{H, W, std::vector<float>(N)}; for (size_t i = 0; i < N; ++i) d.v[i] = Wp->v[i] - Gt.v[i]; R.push_back(gauss2(d, 1.0)); }
    auto inner = [&](size_t i) { int y = (int)(i / W), x = (int)(i % W); return y >= EV && y < H - EV && x >= EV && x < W - EV; };
    std::vector<double> ds = sDs; std::sort(ds.begin(), ds.end()); ds.erase(std::unique(ds.begin(), ds.end()), ds.end());
    Img out = Gt; std::vector<float> wsum(N, 0.0f); double rj = 0, rn = 0; bool any = false;
    for (double s : ds) {
        Wm m = wmerge(Gt, Ws, s);
        for (size_t i = 0; i < N; ++i) if (sDs[idx[i]] == s) { out.v[i] = m.o.v[i]; wsum[i] = m.w[0].v[i] + m.w[1].v[i]; }
        if (s > 0) { any = true; float ks = (float)(K * s);
            for (auto& r : R) for (size_t i = 0; i < N; ++i) if (sDs[idx[i]] == s && inner(i)) { rn += 1; rj += std::fabs(r.v[i]) > ks; } }
    }
    rejPct = any ? 100.0 * rj / std::max(1.0, rn) : NAN; double ws = 0, wn = 0; for (size_t i = 0; i < N; ++i) if (inner(i)) { ws += wsum[i]; wn += 1; } wMean = ws / wn / 2;
    return out;
}
// --merge <dir> <tag>: <tag>.frames.f32 (3 C C), <tag>.pyws.f32 (2 C C), <tag>.sd.txt (lines: arm s0..s5). Writes <tag>.cpp.<arm>.{chain,wsin}.f32,
// <tag>.cpp.ws.f32 (2 C C), <tag>.cpp.fl.f32 (fy0, fx0, fy1, fx1); prints ARM lines (rejection %, mean weight).
int mergeMode(char** a)
{
    std::string pre = std::string(a[0]) + "/" + a[1];
    auto rd = [&](const std::string& p, size_t& n) { std::ifstream f(p, std::ios::binary | std::ios::ate); n = (size_t)f.tellg() / 4; f.seekg(0); std::vector<float> v(n); f.read((char*)v.data(), (std::streamsize)(n * 4)); if (!f) { std::fprintf(stderr, "read failed %s\n", p.c_str()); std::exit(2); } return v; };
    size_t n = 0; std::vector<float> fr = rd(pre + ".frames.f32", n); int C = (int)std::lround(std::sqrt((double)n / 3)); size_t P = (size_t)C * C;
    if ((size_t)3 * P != n) return 2;
    Img I[3]; for (int k = 0; k < 3; ++k) I[k] = Img{C, C, std::vector<float>(fr.begin() + k * P, fr.begin() + (k + 1) * P)};
    std::vector<float> pw = rd(pre + ".pyws.f32", n); if (n != 2 * P) return 2;
    Img PW[2]; for (int k = 0; k < 2; ++k) PW[k] = Img{C, C, std::vector<float>(pw.begin() + k * P, pw.begin() + (k + 1) * P)};
    const Img& Gt = I[1];
    {   // instrument self-test: wmerge identity (Ws = Gt) and strength 0 exact
        Wm m = wmerge(Gt, {&Gt, &Gt}, 2.0); double md = 0; for (size_t i = 0; i < P; ++i) md = std::max(md, (double)std::fabs(m.o.v[i] - Gt.v[i]));
        Wm z = wmerge(Gt, {&PW[0], &PW[1]}, 0.0); size_t bad = 0; for (size_t i = 0; i < P; ++i) bad += z.o.v[i] != Gt.v[i];
        std::printf("SELFTEST\twmerge_identity_maxdiff %.3g\tsd0_mismatch %zu\n", md, bad); if (md >= 1e-4 || bad) return 1; }
    Img CW[2]; std::ofstream fl(pre + ".cpp.fl.f32", std::ios::binary);
    for (int k = 0; k < 2; ++k) { const Img& Nb = I[k == 0 ? 0 : 2]; double gap = 0; auto s = phasecorr(Gt, Nb, &gap); std::vector<Rec> rec; std::vector<double> es;
        auto f = align(Gt, Nb, s.first, s.second, kRemoverRC, kRemoverRF, rec, &es); CW[k] = warp_bic(Nb, f.first, f.second);
        fl.write((char*)f.first.data(), (std::streamsize)(P * 4)); fl.write((char*)f.second.data(), (std::streamsize)(P * 4));
        double em = 0; for (double e : es) em = std::max(em, e); std::printf("FLOW\t%d\tRC %d RF %d\tseed %d %d\tpcgap %.4f\tedge_max %.2f\n", k, kRemoverRC, kRemoverRF, s.first, s.second, gap, em); std::fflush(stdout); }
    { std::ofstream w(pre + ".cpp.ws.f32", std::ios::binary); for (int k = 0; k < 2; ++k) w.write((char*)CW[k].v.data(), (std::streamsize)(P * 4)); }
    std::ifstream sf(pre + ".sd.txt"); std::string arm;
    while (sf >> arm) { std::vector<double> sd(6); for (auto& x : sd) sf >> x;
        for (int mode = 0; mode < 2; ++mode) { double rp = 0, wm = 0; Img o = mode == 0 ? compose(Gt, {&CW[0], &CW[1]}, sd, 96, rp, wm) : compose(Gt, {&PW[0], &PW[1]}, sd, 96, rp, wm);
            std::ofstream(pre + ".cpp." + arm + (mode == 0 ? ".chain.f32" : ".wsin.f32"), std::ios::binary).write((char*)o.v.data(), (std::streamsize)(P * 4));
            std::printf("ARM\t%s\t%s\treject_pct %.6f\tw_mean %.6f\n", arm.c_str(), mode == 0 ? "chain" : "wsin", rp, wm); } }
    std::fflush(stdout); return 0;
}
// P594g --mergeR <dir> <tag> <H> <W> <s0y> <s0x> <s1y> <s1x>: as --merge (flows + warped neighbours only) on a non-square H x W frame dump
// (<tag>.frames.f32 = 3 H W) with the integer seeds GIVEN (no phasecorr): the per-stage reference for the in-product FULL chain. Writes .cppR.fl.f32, .cppR.ws.f32.
int mergeRMode(char** a)
{
    std::string pre = std::string(a[0]) + "/" + a[1]; const int H = std::atoi(a[2]), W = std::atoi(a[3]); const int sd[2][2] = {{std::atoi(a[4]), std::atoi(a[5])}, {std::atoi(a[6]), std::atoi(a[7])}};
    std::ifstream f(pre + ".frames.f32", std::ios::binary | std::ios::ate); const size_t P = (size_t)H * W; if (!f || H <= 0 || W <= 0 || (size_t)f.tellg() != 3 * P * 4) return 2;
    f.seekg(0); std::vector<float> fr(3 * P); f.read((char*)fr.data(), (std::streamsize)(3 * P * 4)); if (!f) return 2;
    Img I[3]; for (int k = 0; k < 3; ++k) I[k] = Img{H, W, std::vector<float>(fr.begin() + k * P, fr.begin() + (k + 1) * P)};
    const Img& Gt = I[1]; std::ofstream fl(pre + ".cppR.fl.f32", std::ios::binary), ws(pre + ".cppR.ws.f32", std::ios::binary);
    for (int k = 0; k < 2; ++k) { const Img& Nb = I[k == 0 ? 0 : 2]; std::vector<Rec> rec; std::vector<double> es;
        auto fv = align(Gt, Nb, sd[k][0], sd[k][1], kRemoverRC, kRemoverRF, rec, &es); Img cw = warp_bic(Nb, fv.first, fv.second);
        fl.write((char*)fv.first.data(), (std::streamsize)(P * 4)); fl.write((char*)fv.second.data(), (std::streamsize)(P * 4)); ws.write((char*)cw.v.data(), (std::streamsize)(P * 4));
        { std::ofstream c(pre + ".cppR.calls" + std::to_string(k) + ".bin", std::ios::binary);   // P604g: pick records (as --alignf) for the near-tie attribution
          for (auto& r : rec) { int32_t h[3] = {r.ny, r.nx, r.R}; c.write((char*)h, 12); c.write((char*)r.k.data(), (std::streamsize)(r.k.size() * 4));
            c.write((char*)r.bc.data(), (std::streamsize)(r.bc.size() * 4)); c.write((char*)r.sc.data(), (std::streamsize)(r.sc.size() * 4)); } }
        double em = 0; for (double e : es) em = std::max(em, e); std::printf("FLOWR\t%d\t%dx%d\tRC %d RF %d\tseed %d %d (given)\tedge_max %.2f\n", k, W, H, kRemoverRC, kRemoverRF, sd[k][0], sd[k][1], em); }
    std::fflush(stdout); return 0;
}
// --alignf <frames.f32> <slotG> <slotN> <outprefix> <RF>: C x C float32 frame dump (as --merge); phasecorr seed + align; writes .calls.bin
// (per call: ny nx R int32, k int32, bc f32, sc f32 = second-best cost), .fy.bin, .fx.bin. Near-tie attribution (P378).
int alignfMode(char** a)
{
    std::ifstream f(a[0], std::ios::binary | std::ios::ate); size_t n = (size_t)f.tellg() / 4; f.seekg(0); std::vector<float> fr(n); f.read((char*)fr.data(), (std::streamsize)(n * 4));
    if (!f) return 2; int C = (int)std::lround(std::sqrt((double)n / 3)); size_t P = (size_t)C * C; if (3 * P != n) return 2;
    int sG = std::atoi(a[1]), sN = std::atoi(a[2]), RF = std::atoi(a[4]); std::string pre = a[3]; if (RF < 1 || RF > 16) return 2;
    Img G{C, C, std::vector<float>(fr.begin() + sG * P, fr.begin() + (sG + 1) * P)}, N{C, C, std::vector<float>(fr.begin() + sN * P, fr.begin() + (sN + 1) * P)};
    double gap = 0; auto s = phasecorr(G, N, &gap); std::vector<Rec> rec; auto fl = align(G, N, s.first, s.second, kMeterRC, RF, rec);
    std::ofstream c(pre + ".calls.bin", std::ios::binary);
    for (auto& r : rec) { int32_t h[3] = {r.ny, r.nx, r.R}; c.write((char*)h, 12); c.write((char*)r.k.data(), (std::streamsize)(r.k.size() * 4));
        c.write((char*)r.bc.data(), (std::streamsize)(r.bc.size() * 4)); c.write((char*)r.sc.data(), (std::streamsize)(r.sc.size() * 4)); }
    std::ofstream(pre + ".fy.bin", std::ios::binary).write((char*)fl.first.data(), (std::streamsize)(P * 4));
    std::ofstream(pre + ".fx.bin", std::ios::binary).write((char*)fl.second.data(), (std::streamsize)(P * 4));
    std::printf("ALIGNF\tRC %d RF %d\tseed %d %d\tpcgap %.4f\tcalls %zu\n", kMeterRC, RF, s.first, s.second, gap, rec.size()); return 0;
}
// --align <tiles-u16.raw> <slotG> <slotN> <tile> <seedy> <seedx> <outprefix>: writes .calls.bin, .fy.bin, .fx.bin, .w.bin (float32 / int32 LE).
int alignMode(char** a)
{
    const int T = 512; int sG = std::atoi(a[1]), sN = std::atoi(a[2]), j = std::atoi(a[3]), sy = std::atoi(a[4]), sx = std::atoi(a[5]); std::string pre = a[6];
    auto load = [&](int slot) { Img im{T, T, std::vector<float>((size_t)T * T)}; std::ifstream f(a[0], std::ios::binary); std::vector<uint16_t> u((size_t)T * T);
        f.seekg((std::streamoff)(((size_t)slot * 16 + j) * T * T * 2)); f.read((char*)u.data(), (std::streamsize)(u.size() * 2)); if (!f) { std::fprintf(stderr, "read failed\n"); std::exit(2); }
        for (size_t i = 0; i < u.size(); ++i) im.v[i] = (float)u[i]; return im; };
    Img G = load(sG), N = load(sN);
    // instrument self-test: warp_bic at the zero field is the identity; gauss2 of a delta sums to ~1 and is symmetric
    { std::vector<float> z((size_t)T * T, 0.0f); Img w = warp_bic(G, z, z); int bad = 0; for (size_t i = 0; i < w.v.size(); ++i) bad += w.v[i] != G.v[i];
      Img d{33, 33, std::vector<float>(33 * 33, 0.0f)}; d.v[16 * 33 + 16] = 1; Img gd = gauss2(d, 1.0); double s = 0; int asym = 0;
      for (int y = 0; y < 33; ++y) for (int x = 0; x < 33; ++x) { s += gd.at(y, x); asym += gd.at(y, x) != gd.at(32 - y, 32 - x); }
      std::printf("SELFTEST\twarp_bic_zero_mismatch %d\tgauss2_delta_sum %.9f\tasym %d\n", bad, s, asym); if (bad || asym || std::fabs(s - 1) > 1e-5) return 1; }
    std::vector<Rec> rec; auto fl = align(G, N, sy, sx, kMeterRC, kMeterRF, rec); Img Wb = warp_bic(N, fl.first, fl.second);
    std::ofstream c(pre + ".calls.bin", std::ios::binary);
    for (auto& r : rec) { int32_t h[3] = {r.ny, r.nx, r.R}; c.write((char*)h, 12); c.write((char*)r.k.data(), (std::streamsize)(r.k.size() * 4)); c.write((char*)r.bc.data(), (std::streamsize)(r.bc.size() * 4)); }
    std::ofstream(pre + ".fy.bin", std::ios::binary).write((char*)fl.first.data(), (std::streamsize)(fl.first.size() * 4));
    std::ofstream(pre + ".fx.bin", std::ios::binary).write((char*)fl.second.data(), (std::streamsize)(fl.second.size() * 4));
    std::ofstream(pre + ".w.bin", std::ios::binary).write((char*)Wb.v.data(), (std::streamsize)(Wb.v.size() * 4));
    std::printf("ALIGN\tcalls %zu\tdone\n", rec.size()); return 0;
}
}

int main(int argc, char** argv)
{
    if (argc == 2 && std::string(argv[1]) == "--selftest") return selftest();
    if (argc == 9 && std::string(argv[1]) == "--align") return fe::alignMode(argv + 2);
    if (argc == 5 && std::string(argv[1]) == "--front") return fe::frontMode(argv + 2);
    if (argc == 4 && std::string(argv[1]) == "--merge") return fe::mergeMode(argv + 2);
    if (argc == 10 && std::string(argv[1]) == "--mergeR") return fe::mergeRMode(argv + 2);
    if (argc == 7 && std::string(argv[1]) == "--alignf") return fe::alignfMode(argv + 2);
    if (argc != 3) { std::fprintf(stderr, "usage: grain_meter_ref --selftest | <dir> <none|G3>\n"); return 2; }
    std::string dir = std::string(argv[1]) + "/"; size_t n = 0; double khp = 0;
    { std::ifstream f(dir + "n.txt"); f >> n; } { std::ifstream f(dir + "khp.txt"); f >> khp; }
    std::vector<double> pb, ge, lvl; std::vector<float> fm; std::vector<int64_t> t, j;
    if (!n || !(khp > 0) || !readBin(dir + "pb.bin", pb, n) || !readBin(dir + "fm.bin", fm, n) || !readBin(dir + "ge.bin", ge, n) ||
        !readBin(dir + "lvl.bin", lvl, n) || !readBin(dir + "t.bin", t, n) || !readBin(dir + "j.bin", j, n)) { std::fprintf(stderr, "input read failed\n"); return 2; }
    std::vector<Block> all(n); for (size_t i = 0; i < n; ++i) all[i] = {pb[i], fm[i], ge[i], lvl[i], t[i], j[i]};
    std::printf("INPUT\tblocks %zu\tkhp %.17g\n", n, khp);
    print(meter(all, khp, std::string(argv[2]) == "G3"));
    return 0;
}
