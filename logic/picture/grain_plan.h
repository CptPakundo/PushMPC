// logic/picture/grain_plan.h: grain removal as data (pure: no device, no thread). MakePlan says for a picture size which pictures, buffers and constants
// the removal needs and which steps run in which order; an engine only makes them and runs the steps (Direct3D 11: engine/src/stages/grain_exec.h).
// The shaders are engine/shaders/grain_*.hlsl, one source for every target, named by grain_shaders.inc. Contract: tests/contract/grain.cpp.
//
// Luma only, three pictures in a row; the result is the centre:
//  seed    one whole shift per neighbour, from the 4 x 4 means of one 512 tile (phase correlation)
//  align   per neighbour: pyramids of 4 levels, at each a block search (REG16, S 8) from up to 3 candidates and a 3 x 3 median, 2 refine passes, the flow per pixel
//  warp    the neighbour laid onto the centre along its flow. A picture the meter measures whole (grain_tiles.h IsSd) has no seed; others under 512 in a direction
//          are not measured, so nothing is merged in them, and their neighbours stay where they are
//  cut     how many 16 x 16 blocks changed against either neighbour, and the count of scene starts (it always runs: the scene clock reads it)
//  merge   the centre as it is, then, unless every level is 0, 4 passes: band = digitize(gauss2(G, 1)); per neighbour r = gauss2(W - G, 1), e = gauss2(r^2, 2),
//          w = v / (v + max(0, e - sD^2)) with v = sD^2 / 2, 0 if |r| > 3 sD; out = (G + w0 W0 + w1 W1) / (1 + w0 + w1). sD 0 gives G exactly
//  share   only when asked for, behind the merge: how much of the grain those weights took, per band (grain.h ShareWords, Amounts)
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <numbers>
#include <span>
#include <utility>
#include <vector>
#include "grain.h"
#include "grain_tiles.h"   // IsSd

namespace pm::grain {

// ---- the cut ----
// A block is active iff a block mean > kCutAct (64 + 8: black bars are not); changed iff |mean(G) - mean(Wk)| > kCutDiff (10-bit codes); a centre is a cut against
// Wk iff kCutNum * changed > kCutDen * active (0.30 as an exact ratio). The shaders get the same values
inline constexpr float kCutAct = 72.0f, kCutDiff = 16.0f; inline constexpr uint32_t kCutNum = 10, kCutDen = 3;
inline bool CutTrip(uint32_t active, uint32_t changed) { return active && 1ull * kCutNum * changed > 1ull * kCutDen * active; }
// Does a scene begin with this centre? A run of pictures that differ is open from the first that differs from the one before it, and counts once, at the first that
// does not differ from the one after it: a fast camera is one run, and a cut into it counts when the camera calms (until then its pictures pass through).
// `open` goes from centre to centre, since the statistic of two warped neighbours is not the same from both sides. The twin of GmEpoch
inline bool CutBegins(uint32_t active, uint32_t before, uint32_t after, bool& open)
{
    const bool run = open || CutTrip(active, before);
    open = run && CutTrip(active, after);
    return run && !open;
}
// the cut buffer's words: active, changed against before / after (new for each centre); the scene starts so far, a run is open (kept)
struct CutWords { uint32_t active, before, after, starts, open; };
inline constexpr uint32_t kCutNew = 3;   // the words cleared for each centre

// ---- the constants, as the shaders' cbuffers lay them out ----
// How a luma sample is stored: code (10-bit units) = (v >> shift) * toCode; stored = min(round(code * fromCode), top) << shift
struct Storage { uint32_t shift; float toCode, fromCode; uint32_t top; };
inline constexpr Storage StorageOf(uint32_t bits, uint32_t shift = 0)   // codes of 8 to 16 bits, `shift` bits up in their sample
{
    constexpr uint32_t ours = 10; const float finer = float(1u << std::max(bits, ours)) / float(1u << ours), coarser = float(1u << ours) / float(1u << std::min(bits, ours));
    return {shift, coarser / finer, finer / coarser, (1u << bits) - 1};
}
inline constexpr Storage kP010 = StorageOf(10, 6), kNv12 = StorageOf(8);
struct Raw { const void* data; size_t pitch; };   // a luma picture in normal memory as it is stored, `pitch` bytes a row
struct Shown { void* data; size_t pitch; };       // and room for one
inline constexpr uint32_t SampleBytes(const Storage& s) { return (s.top << s.shift) > UINT8_MAX ? sizeof(uint16_t) : sizeof(uint8_t); }

struct MergeConsts {   // cbuffer GM (grain_merge.hlsl)
    float k1[8][4], k2[16][4];       // gauss taps of sigma 1 (7) and sigma 2 (13), in .x
    float s2[8][4];                  // per band: sD^2, sD^2 / 2, 3 sD, sD
    uint32_t W, H, epHost, epOn;     // the scene starts the levels belong to; 1 = a centre whose count is another passes through
    float cutAct, cutDiff; uint32_t cutNum, cutDen;
    Storage store;
};
struct AlignConsts {   // cbuffer GA (grain_align.hlsl)
    float kg[8][4];                  // gauss taps of sigma 1 (7) in .x
    uint32_t H, W, NY, NX;           // the level's size (GaBmean: of its output), its blocks' grid
    int32_t R, CI, para, pad0;       // search radius, which candidate, sub-pixel step on
    float PEN, BIAS; uint32_t PNY, PNX;   // cost per step away, factor on staying; the coarser level's grid
    Storage store;
    uint32_t OY, OX, pad1, pad2;     // GaCodesIn: the tile's origin in the picture
};
struct SeedConsts { uint32_t N, inverse, columns, base; };   // cbuffer C (grain_seed.hlsl)

inline constexpr double kGaussReach = 3;   // sigmas a gauss reaches
inline void GaussTaps(double sg, float (*out)[4])
{
    double kd[32]; const int r = int(kGaussReach * sg + 0.5), n = 2 * r + 1;
    for (int i = 0; i < n; ++i) { const double x = (i - r) / sg; kd[i] = std::exp(-0.5 * (x * x)); }
    const double s = NpSum(kd, n); for (int i = 0; i < n; ++i) out[i][0] = float(kd[i] / s);
}
inline constexpr double kClipSigmas = 3;   // a difference over this many sD is no grain
// sD = the levels times the strength (grain.h MergeStrength)
inline MergeConsts MakeMergeConsts(const double sD[kBands], uint32_t W, uint32_t H, const Storage& store)
{
    MergeConsts c{}; GaussTaps(1.0, c.k1); GaussTaps(2.0, c.k2);
    for (int b = 0; b < kBands; ++b) { c.s2[b][0] = float(sD[b] * sD[b]); c.s2[b][1] = float(sD[b] * sD[b] / 2); c.s2[b][2] = float(kClipSigmas * sD[b]); c.s2[b][3] = float(sD[b]); }
    c.W = W; c.H = H; c.cutAct = kCutAct; c.cutDiff = kCutDiff; c.cutNum = kCutNum; c.cutDen = kCutDen; c.store = store; return c;
}
inline constexpr uint32_t kBlock = 8;         // a block's side; a tile of the search is 2 x 2 blocks
inline constexpr double kPenalty = 1e-3, kLambda = 256;   // the cost per squared step: always, and per unit of lambda
inline constexpr double kStayBias = 0.98;     // in the levels, staying costs this much of its cost
inline AlignConsts MakeAlignConsts(uint32_t H, uint32_t W, const Storage& store, int R = 1, double lambda = 0, double bias = 1, int candidate = 0, bool para = false)
{
    AlignConsts c{}; GaussTaps(1.0, c.kg);
    c.H = H; c.W = W; c.NY = H / kBlock - 1; c.NX = W / kBlock - 1; c.R = R; c.CI = candidate; c.para = para;
    c.PEN = float(kPenalty + lambda * kLambda); c.BIAS = float(bias); c.PNY = H / 2 / kBlock - 1; c.PNX = W / 2 / kBlock - 1; c.store = store; return c;
}
// the seed's tables for n means a side (a power of two), made in doubles and rounded once: the Hann window (n); the twiddles (re, im) of every stage, forward, then inverse
inline std::vector<float> HannWindow(uint32_t n)
{
    std::vector<float> w(n); for (uint32_t i = 0; i < n; ++i) w[i] = float(0.5 - 0.5 * std::cos(2 * std::numbers::pi * i / (n - 1))); return w;
}
inline std::vector<float> Twiddles(uint32_t n)
{
    std::vector<float> t; t.reserve(4 * size_t(n - 1));
    for (int sign : {-1, 1}) for (uint32_t len = 2; len <= n; len *= 2) { const double a = sign * 2 * std::numbers::pi / len; const std::complex<double> step(std::cos(a), std::sin(a)); std::complex<double> w(1);
        for (uint32_t k = 0; k < len / 2; ++k, w *= step) { t.push_back(float(w.real())); t.push_back(float(w.imag())); } }
    return t;
}

// ---- the plan ----
enum class Shader : uint8_t {
#define PM_GRAIN_SHADER(name, file, entry, define) name,
#include "grain_shaders.inc"
#undef PM_GRAIN_SHADER
    Count
};
// what a resource is: the caller's luma picture (whole, with its colour), an own picture, or Data: w elements of h bytes
enum class Form : uint8_t { Luma, R32F, RG32F, RGBA32F, Data };
// how long its contents count: written before they are read, for every centre anew; never written (init, or zeros); zeros at the start, then kept from centre to centre
enum class Life : uint8_t { Centre, Fixed, Kept };
struct Resource { Form form; uint32_t w, h; Life life = Life::Centre; std::vector<float> init = {}; bool operator==(const Resource&) const = default; };
enum : uint16_t { kBefore, kCentre, kAfter, kShown, kOwn };   // the caller's pictures: the raw three, the one the player gets; from kOwn on the engine's

enum class Do : uint8_t { Run, Copy, Clear };   // a shader; uses[0] whole into uses[1]; the first groups[0] words of uses[0] to 0
enum Reg : uint8_t { r0, r1, r2, r3, r4, r5, r6, r7 };   // a register's number in the shaders
enum class How : uint8_t { Texture, Read, Write, Both };   // a register t; a register u that the step reads, writes, or both
struct Use { uint16_t id; uint8_t slot; How how; bool operator==(const Use&) const = default; };
inline constexpr size_t kAxes = 3; using Groups = std::array<uint32_t, kAxes>;
struct Step {
    Do what; Shader shader; uint16_t consts; Groups groups; std::vector<Use> uses;
    bool split = false;   // what is queued so far goes to the card here, so a player that shares it is not held up
    bool operator==(const Step&) const = default;
};
struct Plan {
    uint32_t w = 0, h = 0; bool aligned = false;
    std::vector<Resource> res;
    std::vector<Step> steps; size_t quiet = 0;    // a centre that is shown; with every level 0 only the first `quiet` steps run: the rest is the merge
    std::vector<Step> watch;                      // a centre nobody waits for: the cut is counted on the neighbours as they are, nothing is shown
    std::vector<std::vector<std::byte>> consts;   // a step's cbuffer b0; consts[0] = MergeConsts, the caller's for each centre
    uint16_t cut = 0, seed[2] = {};               // CutWords; the seeds of before / after: {dy, dx, the gap to the second peak as float bits, 0}
    uint16_t share = 0;                           // ShareWords of a merged centre; 0: not asked for
};

// which of the steps a centre needs: nothing of it is shown, every level is 0, or all of them
enum class Work : uint8_t { Watch, Quiet, Merge };
inline std::span<const Step> StepsOf(const Plan& p, Work work)
{
    return work == Work::Watch ? std::span(p.watch) : std::span(p.steps).first(work == Work::Quiet ? p.quiet : p.steps.size());
}

inline constexpr uint32_t kSeedTile = 512, kSeedX = 1184, kSeedY = 554;   // the seed's tile: a place of the meter's grid in a 4K picture, moved inside a smaller one
inline constexpr int kLevels = 4, kCandidates = 3, kRefines = 2;
inline constexpr int kReachCoarse = 8, kReachFine = 4;                     // search radius at the coarsest level, at the others
inline constexpr uint32_t kOffsets = (2 * kReachCoarse + 1) * (2 * kReachCoarse + 1);
inline constexpr uint32_t kCutBlock = 16, kGroup = 64;                     // the cut's blocks; threads of the linear passes
// GaPickP shares a tile's offsets out to many threads: faster where the tiles are few (measured in P564 and P565: from 32K tiles on the plain one is)
inline constexpr uint32_t kPickTiles = 16384, kPickWide = 128, kPickSome = 32, kMaxGroups = 32768;

class PlanMaker {
public:
    PlanMaker(uint32_t w, uint32_t h, const Storage& store, bool share) : st(store), share_(share) { p.w = w; p.h = h; small_ = pushmpc::grainmeter::IsSd(int(w), int(h)); p.aligned = small_ || (w >= kSeedTile && h >= kSeedTile); }
    Plan Make()
    {
        p.res.assign(kOwn, Resource{Form::Luma, p.w, p.h}); p.consts.emplace_back(sizeof(MergeConsts));
        zeroSeed = Data(1, sizeof(float[4]), Life::Fixed); beside[0] = Pic(p.w, p.h); beside[1] = Pic(p.w, p.h);
        p.cut = Data(sizeof(CutWords) / sizeof(uint32_t), sizeof(uint32_t), Life::Kept);
        Stay(); Count(); p.watch = p.steps;
        if (p.aligned) { p.steps.clear();
            if (small_) p.seed[0] = p.seed[1] = zeroSeed; else Seeds();   // small: the coarsest search alone reaches kReachCoarse << (kLevels - 1) = 64 pixels
            Align(); Count(); }
        Merge(); return std::move(p);
    }

private:
    struct Level { uint32_t w, h; uint16_t half, centre, beside, work, field[kCandidates]; };   // work: a pyramid's blurred picture, a search's moved one
    static constexpr uint32_t Over(uint32_t px, uint32_t side = kBlock) { return (px + side - 1) / side; }
    static constexpr uint16_t Raw(int n) { return n ? kAfter : kBefore; }
    static Use T(uint8_t slot, uint16_t id) { return {id, slot, How::Texture}; }
    static Use R(uint8_t slot, uint16_t id) { return {id, slot, How::Read}; }
    static Use W(uint8_t slot, uint16_t id) { return {id, slot, How::Write}; }
    static Use B(uint8_t slot, uint16_t id) { return {id, slot, How::Both}; }
    uint16_t Add(Resource r) { p.res.push_back(std::move(r)); return uint16_t(p.res.size() - 1); }
    uint16_t Pic(uint32_t w, uint32_t h, Form f = Form::R32F, Life l = Life::Centre) { return Add({f, w, h, l}); }
    uint16_t Data(uint32_t n, uint32_t bytes, Life l = Life::Centre, std::vector<float> init = {}) { return Add({Form::Data, n, bytes, l, std::move(init)}); }
    template <class C> uint16_t Consts(const C& c)   // equal ones are kept once
    {
        std::vector<std::byte> b(sizeof c); std::memcpy(b.data(), &c, sizeof c);
        const auto at = std::find(p.consts.begin() + 1, p.consts.end(), b); if (at != p.consts.end()) return uint16_t(at - p.consts.begin());
        p.consts.push_back(std::move(b)); return uint16_t(p.consts.size() - 1);
    }
    void Run(Shader s, uint16_t c, Groups groups, std::initializer_list<Use> uses) { p.steps.push_back({Do::Run, s, c, groups, uses}); }
    void Split() { p.steps.back().split = true; }
    AlignConsts Whole() const { return MakeAlignConsts(p.h, p.w, st); }

    void Codes(uint16_t luma, uint16_t seed, uint16_t out, const AlignConsts& c) { Run(Shader::GaCodesIn, Consts(c), {Over(c.W), Over(c.H), 1}, {T(r3, luma), T(r4, seed), W(r0, out)}); }
    void Seeds()
    {
        constexpr uint32_t kSpectra = 3, n = kSeedTile / 4, all = n * n / kGroup, third = 2 * n * n;   // the spectra: centre, neighbour, their product
        const uint16_t tileCodes = Pic(kSeedTile, kSeedTile), means[3] = {Pic(n, n), Pic(n, n), Pic(n, n)};
        const uint16_t window = Data(n, sizeof(float), Life::Fixed, HannWindow(n)), twiddle = Data(2 * (n - 1), sizeof(float[2]), Life::Fixed, Twiddles(n));
        const uint16_t field = Data(kSpectra * n * n, sizeof(float[2])), mean = Data(2, sizeof(float));
        AlignConsts tile = MakeAlignConsts(kSeedTile, kSeedTile, st); tile.OX = std::min(kSeedX, p.w - kSeedTile) & ~1u; tile.OY = std::min(kSeedY, p.h - kSeedTile) & ~1u;
        const uint16_t quarter = Consts(MakeAlignConsts(n, n, st));
        for (uint16_t k : {kCentre, kBefore, kAfter}) { Codes(k, zeroSeed, tileCodes, tile); Run(Shader::GaQuarterMean, quarter, {Over(n), Over(n), 1}, {T(r0, tileCodes), W(r0, means[k])}); }
        for (int k = 0; k < 2; ++k) {
            p.seed[k] = Data(1, sizeof(float[4])); const uint16_t other = means[Raw(k)];
            auto fft = [&](uint32_t inverse, uint32_t columns, uint32_t base, uint32_t two) { Run(Shader::PcFft, Consts(SeedConsts{n, inverse, columns, base}), {n, two, 1}, {T(r3, twiddle), B(r0, field)}); };
            const uint16_t c = Consts(SeedConsts{n, 0, 0, 0});
            Run(Shader::PcMean, c, {2, 1, 1}, {T(r0, means[kCentre]), T(r1, other), W(r1, mean)});
            Run(Shader::PcPrep, c, {all, 2, 1}, {T(r0, means[kCentre]), T(r1, other), T(r2, window), R(r1, mean), W(r0, field)});
            fft(0, 0, 0, 2); fft(0, 1, 0, 2);
            Run(Shader::PcCross, c, {all, 1, 1}, {B(r0, field)});
            fft(1, 0, third, 1); fft(1, 1, third, 1);
            Run(Shader::PcArg, c, {1, 1, 1}, {R(r0, field), W(r2, p.seed[k])});
        }
    }
    void Stay() { for (int n = 0; n < 2; ++n) Codes(Raw(n), zeroSeed, beside[n], Whole()); }
    void Align()
    {
        Level lv[kLevels]; const uint32_t blocks = (p.w / kBlock) * (p.h / kBlock);
        for (int l = 0; l < kLevels; ++l) { const uint32_t w = p.w >> l, h = p.h >> l, nx = w / kBlock - 1, ny = h / kBlock - 1; Level& v = lv[l];
            v = {w, h, Pic(w, h), Pic(w, h), Pic(w, h), Pic(w, h), {}};
            for (int k = 0; k < (l == kLevels - 1 ? 1 : kCandidates); ++k) v.field[k] = Pic(nx, ny, Form::RG32F, l == kLevels - 1 ? Life::Fixed : Life::Centre); }   // the coarsest starts from no motion
        costs = Data(kOffsets * blocks, sizeof(float)); best = Data(blocks, sizeof(float[4])); moved = Data(blocks, sizeof(float[2])); middle = Data(1, sizeof(float[2]));
        const uint16_t flow = Pic(p.w, p.h, Form::RG32F); codes = Pic(p.w, p.h);
        Pyramid(lv, kCentre, zeroSeed, &Level::centre);
        for (int n = 0; n < 2; ++n) {
            Pyramid(lv, Raw(n), p.seed[n], &Level::beside);
            for (int l = kLevels - 1; l >= 0; --l) Search(lv[l], l);
            Flow(lv[0], p.seed[n], flow);
            Run(Shader::GmWarp, 0, {Over(p.w), Over(p.h), 1}, {T(r5, Raw(n)), T(r6, flow), W(r2, beside[n])}); Split();
        }
    }
    void Gauss(const Level& v, uint16_t in, uint16_t out)
    {
        const uint16_t c = Consts(MakeAlignConsts(v.h, v.w, st));
        Run(Shader::GaGaussH, c, {Over(v.w), Over(v.h), 1}, {T(r0, in), W(r0, v.half)}); Run(Shader::GaGaussV, c, {Over(v.w), Over(v.h), 1}, {T(r0, v.half), W(r0, out)});
    }
    void Pyramid(const Level (&lv)[kLevels], uint16_t luma, uint16_t seed, uint16_t Level::*out)
    {
        Codes(luma, seed, codes, Whole()); Gauss(lv[0], codes, lv[0].*out);
        for (int l = 1; l < kLevels; ++l) { const Level &v = lv[l], &up = lv[l - 1];
            Gauss(up, up.*out, up.work); Run(Shader::GaBmean, Consts(MakeAlignConsts(v.h, v.w, st)), {Over(v.w), Over(v.h), 1}, {T(r0, up.work), W(r0, v.*out)}); }
        Split();
    }
    void Pick(const AlignConsts& c, uint16_t from)
    {
        const uint32_t side = 2 * uint32_t(c.R) + 1, offsets = side * side, tiles = c.NX * c.NY, share = tiles > kPickTiles ? 0 : offsets > kPickWide ? 64 : offsets > kPickSome ? 16 : 0;
        const std::initializer_list<Use> uses = {T(r2, from), R(r1, costs), {best, r3, c.CI ? How::Both : How::Write}};
        if (!share) { Run(Shader::GaPick, Consts(c), {Over(c.NX), Over(c.NY), 1}, uses); return; }
        const uint32_t groups = Over(tiles, kGroup / share);
        Run(share == kGroup ? Shader::GaPickP_PK_L64 : Shader::GaPickP_PK_L16, Consts(c), {std::min(groups, kMaxGroups), Over(groups, kMaxGroups), 1}, uses);
    }
    // the neighbour moved by a field, its blocks compared with the centre's at every offset, the best taken
    void Compare(const Level& v, Shader warp, uint16_t field, const AlignConsts& c)
    {
        Run(warp, Consts(c), {Over(v.w), Over(v.h), 1}, {T(r1, v.beside), T(r2, field), W(r0, v.work)});
        Run(Shader::GaBlockS, Consts(c), {Over(v.w / kBlock), Over(v.h / kBlock), 1}, {T(r0, v.centre), T(r1, v.work), W(r1, costs)});
        Pick(c, field);
    }
    void Search(const Level& v, int l)
    {
        const bool coarsest = l == kLevels - 1; const double lambda = coarsest ? 0 : 1;
        if (!coarsest) { AlignConsts c = MakeAlignConsts(v.h, v.w, st);
            Run(Shader::GaMedian, Consts(c), {1, 1, 1}, {R(r4, moved), W(r6, middle)});
            for (int k = 0; k < kCandidates; ++k) { c.CI = k; Run(Shader::GaCand, Consts(c), {Over(c.NX), Over(c.NY), 1}, {R(r4, moved), R(r6, middle), W(r5, v.field[k])}); } }
        for (int k = 0; k < (coarsest ? 1 : kCandidates); ++k) Compare(v, Shader::GaWarpBil, v.field[k], MakeAlignConsts(v.h, v.w, st, coarsest ? kReachCoarse : kReachFine, lambda, kStayBias, k, l == 0));
        const AlignConsts c = MakeAlignConsts(v.h, v.w, st); Run(Shader::GaMed3, Consts(c), {Over(c.NX), Over(c.NY), 1}, {R(r3, best), W(r4, moved)}); Split();
    }
    void Flow(const Level& v, uint16_t seed, uint16_t flow)
    {
        AlignConsts c = MakeAlignConsts(v.h, v.w, st, 1, 0, 1, 0, true); const AlignConsts search = c;
        auto field = [&](int from, int to) { c.CI = from; Run(Shader::GaField, Consts(c), {Over(c.NX), Over(c.NY), 1}, {R(r4, moved), R(r3, best), W(r5, v.field[to])}); };   // from: 0 = the median's, 1 = the pick's
        field(0, 0);
        for (int i = 0; i < kRefines; ++i) { Compare(v, Shader::GaWarpBic, v.field[i % 2], search); field(1, (i + 1) % 2); Split(); }
        Run(Shader::GaPix, Consts(search), {Over(v.w), Over(v.h), 1}, {T(r2, v.field[kRefines % 2]), T(r4, seed), W(r5, flow)});
    }
    void Count()
    {
        p.steps.push_back({Do::Clear, {}, 0, {kCutNew, 0, 0}, {W(r0, p.cut)}});
        Run(Shader::GmCut, 0, {Over(p.w, kCutBlock), Over(p.h, kCutBlock), 1}, {T(r0, kCentre), T(r1, beside[0]), T(r2, beside[1]), B(r3, p.cut)});
        Run(Shader::GmEpoch, 0, {1, 1, 1}, {B(r3, p.cut)});
    }
    void Merge()
    {
        const uint16_t a = Pic(p.w, p.h, Form::RGBA32F), b = Pic(p.w, p.h, Form::RGBA32F); const Groups all{Over(p.w), Over(p.h), 1};
        p.steps.push_back({Do::Copy, {}, 0, {}, {T(r0, kCentre), W(r0, kShown)}}); p.quiet = p.steps.size();
        Run(Shader::GmH1, 0, all, {T(r0, kCentre), T(r1, beside[0]), T(r2, beside[1]), W(r0, a)});
        Run(Shader::GmV1, 0, all, {T(r3, a), W(r0, b)});
        Run(Shader::GmH2, 0, all, {T(r3, b), W(r0, a)});
        Run(Shader::GmV2, 0, all, {T(r0, kCentre), T(r1, beside[0]), T(r2, beside[1]), T(r3, a), T(r4, b), T(r7, p.cut), W(r1, kShown)});
        if (!share_) return;
        constexpr uint32_t words = sizeof(ShareWords) / sizeof(uint32_t); p.share = Data(words, sizeof(uint32_t));
        p.steps.push_back({Do::Clear, {}, 0, {words, 0, 0}, {W(r0, p.share)}});
        Run(Shader::GmShare, 0, {Over(p.w, kBlock * math::SHARE_STEP), Over(p.h, kBlock * math::SHARE_STEP), 1}, {T(r3, a), T(r4, b), T(r7, p.cut), B(r4, p.share)});
    }

    Plan p; Storage st; bool share_, small_ = false; uint16_t beside[2] = {}, zeroSeed = 0, codes = 0, costs = 0, best = 0, moved = 0, middle = 0;
};
// share: with the count of what the merge takes (Plan::share), for who puts grain back; nothing else of the plan changes
inline Plan MakePlan(uint32_t w, uint32_t h, const Storage& store, bool share = false) { return PlanMaker(w, h, store, share).Make(); }

}  // namespace pm::grain
