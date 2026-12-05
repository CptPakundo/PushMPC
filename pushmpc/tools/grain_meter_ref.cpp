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

int main(int argc, char** argv)
{
    if (argc == 2 && std::string(argv[1]) == "--selftest") return selftest();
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
