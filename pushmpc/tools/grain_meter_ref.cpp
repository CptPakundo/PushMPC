// Grain meter reference (CPU, standalone): the back end of the per-brightness-band grain meter.
// Input: per-block arrays (pb lag product, fm fractional flow, ge texture, lvl block luma in 10-bit codes, t triplet, j tile)
// as raw little-endian binaries pb/ge/lvl f64, fm f32, t/j i64, plus n.txt (block count) and khp.txt (HP-filter gain).
// Implements: motion gate fm <= 0.20, rule G3 (ge <= 17 or fm <= 0.10), fixed luma bands, rule A (decidable iff n >= 20,
// triplets >= 3, >= 2 tiles with >= 5 blocks), cluster bootstrap over (triplet, tile) clusters (R 4000, fixed seed),
// floor 1.5 code, sparse bands inherit the nearest decided band (distance tie -> lower level), clip state.
// The pixel front end (tiles, flat blocks, warps, pb/fm/ge from frames) is NOT in this tool yet.
// Usage: grain_meter_ref --selftest | grain_meter_ref <dir> <none|G3>        Exit 0 = ok.
#include <algorithm>
#include <cmath>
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

// ---- Pixel front end, part 1: align (m0c.seeded 'REG16' -> m0b.reg_align S 8, RC 8, RF 8, 4 levels, lam 1) and warp_bic.
// Mirrors the Python dtypes; tile costs are summed in double and stored as float32 (robust, not bit-identical to numpy's order).
namespace fe {
struct Img { int H = 0, W = 0; std::vector<float> v; float at(int y, int x) const { return v[(size_t)y * W + x]; } };
struct Fld { int ny = 0, nx = 0; std::vector<float> v; float& at(int y, int x, int c) { return v[((size_t)y * nx + x) * 2 + c]; }
             float at(int y, int x, int c) const { return v[((size_t)y * nx + x) * 2 + c]; } };
static int clampi(int a, int lo, int hi) { return a < lo ? lo : (a > hi ? hi : a); }
Img gauss2(const Img& f, double sg)
{
    int r = (int)(3 * sg + 0.5), n = 2 * r + 1; std::vector<double> kd(n); double s = 0;
    for (int i = 0; i < n; ++i) { double x = (i - r) / sg; kd[i] = std::exp(-0.5 * (x * x)); s += kd[i]; }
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
struct Srch { Fld d; std::vector<float> C; int R = 0, ny = 0, nx = 0; std::vector<int> jy, jx; std::vector<float> bc; std::vector<uint8_t> edge; };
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
    s.d = Fld{s.ny, s.nx, std::vector<float>((size_t)nt * 2)}; s.jy.resize(nt); s.jx.resize(nt); s.bc.resize(nt); s.edge.resize(nt);
    for (int t = 0; t < nt; ++t) { int k = 0; float bv = s.C[t]; for (int q = 1; q < n * n; ++q) if (s.C[(size_t)q * nt + t] < bv) { bv = s.C[(size_t)q * nt + t]; k = q; }
        s.jy[t] = k / n; s.jx[t] = k % n; s.bc[t] = bv; s.edge[t] = s.jy[t] == 0 || s.jy[t] == 2 * R || s.jx[t] == 0 || s.jx[t] == 2 * R;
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
struct Rec { int ny, nx, R; std::vector<int> k; std::vector<float> bc; };
// p127.align(Gt, Nb, 8) with the phasecorr seed taken as input (shift_int applied).
std::pair<std::vector<float>, std::vector<float>> align(const Img& Yt, const Img& Yn0, int sy0, int sx0, std::vector<Rec>& rec)
{
    const int S = 8, LEVELS = 4, RC = 8, RF = 8; const double lam = 1.0, c0 = S - 0.5; Img Yn = Yn0;
    for (int y = 0; y < Yn.H; ++y) for (int x = 0; x < Yn.W; ++x) Yn.v[(size_t)y * Yn.W + x] = Yn0.at(clampi(y + sy0, 0, Yn.H - 1), clampi(x + sx0, 0, Yn.W - 1));
    std::vector<Img> Lt{gauss2(Yt, 1.0)}, Ln{gauss2(Yn, 1.0)};
    for (int l = 1; l < LEVELS; ++l) { Lt.push_back(bmean2(gauss2(Lt.back(), 1.0))); Ln.push_back(bmean2(gauss2(Ln.back(), 1.0))); }
    auto log = [&](const Srch& s) { Rec r{s.ny, s.nx, s.R, {}, s.bc}; r.k.resize(s.jy.size()); for (size_t t = 0; t < s.jy.size(); ++t) r.k[t] = s.jy[t] * (2 * s.R + 1) + s.jx[t]; rec.push_back(r); };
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
        Fld bestF; std::vector<float> bestc;
        for (auto& P : cands) {
            Fld pf = pix(P, H, W, S); std::vector<double> Wn = warp_bil(Ln[l], pf); Srch s = search(Lt[l], Wn, R, S, lm, 0.98); log(s);
            Fld Fc = P; for (size_t i = 0; i < Fc.v.size(); ++i) Fc.v[i] = P.v[i] + s.d.v[i];
            if (l == 0) { Fld p = para(s); for (size_t i = 0; i < Fc.v.size(); ++i) Fc.v[i] = Fc.v[i] + p.v[i]; }
            if (bestc.empty()) { bestc = s.bc; bestF = Fc; }
            else for (size_t t = 0; t < bestc.size(); ++t) if (s.bc[t] < bestc[t]) { bestc[t] = s.bc[t]; bestF.v[2 * t] = Fc.v[2 * t]; bestF.v[2 * t + 1] = Fc.v[2 * t + 1]; }
        }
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
    std::vector<Rec> rec; auto fl = align(G, N, sy, sx, rec); Img Wb = warp_bic(N, fl.first, fl.second);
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
