// logic/auto/costs.h - the cost model's predict(): a fitted per-stage law per key, answered with a confidence tag.
// The second part is the table of priors: one row per cost Auto starts from before this PC has measured it.
// Pure code (C++17): no OS, no GPU, no I/O. Built on logic/measure/robust.h. First slice (MEAS1 round M1): one stage law per
// key (source-size slot, quantile level); co-run terms, priors, capacity/slack and fits() arrive in later rounds.
// Key rule (design s9): one slot per source size from the start; no pooling across source sizes here.
#pragma once
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include "../measure/robust.h"

namespace pm::costs {

// Where a measured cost is kept: per GPU, source size and output height (the key rule above); the Linux NVIDIA optical-flow tier's file
inline std::string FlowCostKey(const std::string& gpu, int w, int h, int outH) { return gpu + "|" + std::to_string(w) + "x" + std::to_string(h) + "|" + std::to_string(outH); }

enum class Confidence { Measured, Interpolated, Extrapolated, None };

inline const char* name(Confidence c) {
    switch (c) {
        case Confidence::Measured: return "measured";
        case Confidence::Interpolated: return "interpolated";
        case Confidence::Extrapolated: return "extrapolated";
        default: return "none";
    }
}

struct Sample { double workMpx; double ms; };  // one per-arm statistic (median or a quantile) of one stage

struct Estimate {
    double ms = std::nan("");        // the law at this work size
    double hi = std::nan("");        // ms + model-error margin; NaN when no margin is defined
    Confidence confidence = Confidence::None;
};

// A stage law for one key at one quantile level: fit from per-arm statistics; the margin is the caller's chosen quantile of
// the scored residuals (model error), never a constant. The policy (quantile level) is an argument, not a default.
struct StageLaw {
    measure::AffineFit fit;
    std::vector<double> sizes;

    static StageLaw from(const std::vector<Sample>& s) {
        StageLaw l;
        std::vector<double> x, y;
        for (const auto& p : s) { x.push_back(p.workMpx); y.push_back(p.ms); }
        l.fit = measure::fitAffine(x, y);
        l.sizes = x;
        return l;
    }

    Estimate predict(double workMpx, const measure::ResidualScorer* scored = nullptr, double marginQuantile = -1) const {
        Estimate e;
        if (!fit.ok) return e;
        e.ms = fit.at(workMpx);
        bool atSample = false;
        for (double s : sizes) atSample = atSample || s == workMpx;
        e.confidence = atSample ? Confidence::Measured
                     : fit.inside(workMpx) ? Confidence::Interpolated : Confidence::Extrapolated;
        if (scored && marginQuantile >= 0 && !scored->law.empty())
            e.hi = e.ms + std::max(0.0, scored->lawQuantile(marginQuantile));
        return e;
    }
};

// ---- the priors: what Auto counts for a stage before this PC has measured it. ONE row per cost: its values and where they were
// measured ("no measurement cited": an estimate, or a number whose run is not on record). Unless the row says otherwise: GPU ms
// per source frame for a 4K output on an RTX 5090, times the card factor elsewhere. A run's copy is pm::Costs, whose defaults
// are these rows; a measurement of this PC replaces the copy's value, never the row.
// "harness" = pushcore's GPU harness on an RTX 5090, 1080p -> 4K, D3D12 time stamps (gpu-best 4b).
enum class Id : uint8_t {
    VsrStandard, VsrHighBitrate, VsrStreaming, VsrArtifact, VsrP95, DlssSr, FsrSr, NisSr, IntelVsr, XessSr, AnimeSr, AnimeSrTransfer,
    VfgMedium, VfgHigh, VfgLowShare, DlssgFlow, DlssgPerFrame, DlssgLiteShare, HelixNextShare, PfFirst, PfNext, PfRebuild,
    FsrFg, NvofEngine, NvofInterpShare, AmdFrc, VplFi, XefgFlow, XefgPerFrame,
    VfgSize, PfSize, Deband1080, DebandStrength, Base4k, Signs4k, LineArt4k, Nr, Hdr4k, Itm4k, CoreToneMap4k, GuardScore, RendererToneMap4k, Compose4k,
    Count   // last
};
inline constexpr size_t kMaxPoints = 15;   // the frame generation curves: multipliers 2x to 16x
struct Prior { Id id; double v[kMaxPoints]; const char* source; };
inline constexpr Prior kPriors[] = {
    // upscalers; RTX VSR: level 1..4, medians (VsrP95 raises them, as it does every upscaler below but the anime models)
    { Id::VsrStandard, { 0.61, 0.76, 1.59, 2.40 }, "harness" },
    { Id::VsrHighBitrate, { 1.19, 1.80, 2.73, 4.40 }, "harness, VFX quality 16 to 19" },
    { Id::VsrStreaming, { 1.59, 1.59, 4.52, 4.52 }, "harness, VFX quality 21 (levels 1, 2) and 23 (levels 3, 4; with other GPU load)" },
    { Id::VsrArtifact, { 1.46, 3.60, 5.70, 7.77 }, "no measurement cited; 4K -> 4K, levels 2 and 3 interpolated" },
    { Id::VsrP95, { 1.20 }, "no measurement cited; factor from median to p95" },
    { Id::DlssSr, { 0.99 }, "harness (median), 1080p to 4K without its flow, as it runs by default (no history); 1.29 with it" },
    { Id::FsrSr, { 0.65 }, "harness: 0.62 with its flow (median)" },
    { Id::NisSr, { 0.19 }, "harness (median)" },
    { Id::IntelVsr, { 2.0 }, "no measurement cited; estimate until the self-test measured it" },
    { Id::XessSr, { 3.5 }, "no measurement cited; estimate for Arc (XMX) until the self-test measured it" },
    { Id::AnimeSr, { 0.5, 0.5, 0.5, 1.5, 1.5, 1.5, 29.0, 0.3, 0.5, 2.5, 25.0 }, "ms per INPUT megapixel (DirectML / TensorRT-RTX, FP16), by anime_sr.h's models; scaled from a published RealESRGAN-compact speed figure" },
    { Id::AnimeSrTransfer, { 0.35 }, "no measurement cited; host round trip per megapixel (source in + output out, PCIe 4/5), no card factor" },
    // frame generation, p95. VFG: the batch at 2x, 3x ... 16x; PushFlow: Fast, Balanced, Quality
    { Id::VfgMedium, { 4.22, 7.12, 10.02, 13.78, 14.91, 18.71, 22.51, 25.09, 27.66, 30.38, 33.09, 35.80, 38.51, 41.22, 43.93 },
      "RTX 5090, 3840x2080 after VSR 4 x 1/0.963, the slower of two runs (10x, 12x, 16x: 2026-11-26, 26.6 / 31.9 / 42.3 ms; 8x 20.3 in the same runs); 3x, 7x, 9x, 11x, 13x to 15x interpolated" },
    { Id::VfgHigh, { 9.39, 17.72, 26.04, 34.74, 44.14, 53.50, 62.91, 72.32, 81.73, 91.14, 100.55, 109.96, 119.37, 128.78, 138.19 },
      "as VfgMedium up to 8x (3x, 7x interpolated); above 8x extrapolated: 9.4 ms more per frame" },
    { Id::VfgLowShare, { 0.40 }, "share of Medium: 0.35 to 0.4 in the harness's 1080p quality runs" },
    { Id::DlssgFlow, { 1.8 }, "no measurement cited; FidelityFX flow and its refinement per source frame" },
    { Id::DlssgPerFrame, { 1.2 }, "harness: 2x 1.47, 4x 3.87 ms" },
    { Id::DlssgLiteShare, { 0.62 }, "no measurement cited here; FG Lite skips the second network: 29 to 34 % less per frame at 2x, 45 % at 4x in the port's RTX 3070 figures" },
    { Id::HelixNextShare, { 0.3 }, "no measurement cited here; each frame after the first, from HelixSR's BC-250 1080p figures: 2.1 ms for 2x, 3.2 ms for 4x" },
    { Id::PfFirst, { 4.49, 5.68, 11.96 }, "harness, 2x" },
    { Id::PfNext, { 3.15, 3.93, 11.40 }, "harness, 4x less 2x, per frame" },
    { Id::PfRebuild, { 0.8, 0.8, 0.8 }, "no measurement cited; estimate for one full-size pass without the network (above 4x); the speed test measures it" },
    { Id::FsrFg, { 4.2 }, "no measurement cited; 2x with FidelityFX flow (harness: 2.31 ms without it)" },
    { Id::NvofEngine, { 2.0 }, "RTX 5090, 2x, 1080p -> 4K NIS, 2026-11-25: graph 4.9 to 5.0 ms against FSR FG's 3.0; NVIDIA's flow engine per source frame, no card factor" },
    { Id::NvofInterpShare, { 0.6 }, "share of FsrFg without its flow, from the same runs as NvofEngine" },
    { Id::AmdFrc, { 6.7 }, "harness, 2x" },
    { Id::VplFi, { 12.0 }, "no measurement cited; estimate for Arc at 1080p per generated frame, until the self-test measured it" },
    { Id::XefgFlow, { 1.8 }, "no measurement cited; taken as DlssgFlow" },
    { Id::XefgPerFrame, { 4.0 }, "no measurement cited; estimate for Arc with the card factor" },
    { Id::VfgSize, { 0.75, 0.25 }, "VFG and DLSS-G by output size: the fixed share, the share per 4K picture; a Medium frame took 2.2 to 2.8 ms from 1080p to 4K" },
    { Id::PfSize, { 0.6, 0.4 }, "no measurement cited; PushFlow by output size, as VfgSize" },
    // the rest of the graph and of the screen
    { Id::Deband1080, { 0.15 }, "no measurement cited; medium strength at 1080p, p95" },
    { Id::DebandStrength, { 0.6, 1.0, 1.8, 1.2 }, "no measurement cited; share of Deband1080: Low, Medium, High, the anime preset (2 iterations, radius 24)" },
    { Id::Base4k, { 0.45 }, "no measurement cited; colour, conversion, upload: the graph minus its stages" },
    { Id::Signs4k, { 0.45 }, "no measurement cited; the sign hold's pass over the whole picture (a study's range: 0.3 to 0.6 ms)" },
    { Id::LineArt4k, { 0.2 }, "no measurement cited; per generated frame (a study's range: 1 to 2 ms per source frame at 8x)" },
    { Id::Nr, { 4.0 }, "no measurement cited; at 1080p work size, p95; logic/auto/caps.h has the families' own" },
    { Id::Hdr4k, { 2.0 }, "no measurement cited" },
    { Id::Itm4k, { 0.2 }, "no measurement cited; estimate" },
    { Id::CoreToneMap4k, { 0.10 }, "no measurement cited; estimate (BT.2390 at ingress)" },
    { Id::GuardScore, { 0.3 }, "0.25 to 0.29 ms: scene score + Fourier-Mellin (round 5; GPU not on record)" },
    // per SHOWN frame: the extra batch time of VFG 10x in MPC-HC against 26.6 ms p95 in the harness, RTX 5090, 2026-11-26
    { Id::RendererToneMap4k, { 0.38 }, "4K HDR10 on the SDR desktop, fullscreen: 31.0 ms" },
    { Id::Compose4k, { 0.33 }, "SDR fullscreen 27.2 ms, windowed 30.5 ms; HDR10 31.0 and 34.0 ms" },
};   // kPriors
constexpr size_t points(const Prior& p) { size_t n = 0; while (n < kMaxPoints && p.v[n] > 0) ++n; return n; }
constexpr bool complete()   // every id has its row, in the enum's order, with a value and a source
{
    if (sizeof(kPriors) / sizeof(kPriors[0]) != size_t(Id::Count)) return false;
    for (size_t i = 0; i < size_t(Id::Count); ++i)
        if (size_t(kPriors[i].id) != i || points(kPriors[i]) == 0 || !kPriors[i].source || !*kPriors[i].source) return false;
    return true;
}
static_assert(complete(), "costs: one row per id, in order, with a source");
// a row's only value / its N values (a count that does not match the row does not compile)
template <Id I> constexpr double prior() { static_assert(points(kPriors[size_t(I)]) == 1, "costs: not a single value"); return kPriors[size_t(I)].v[0]; }
template <Id I, size_t N> constexpr std::array<double, N> priors()
{
    static_assert(points(kPriors[size_t(I)]) == N, "costs: another number of values");
    std::array<double, N> a{};
    for (size_t i = 0; i < N; ++i) a[i] = kPriors[size_t(I)].v[i];
    return a;
}

// ---- the laws every route's Auto shares, ms per source frame for an output of pix 4K pictures. C: the route's Costs
// a stage's cost against its cost at 4K: a fixed share and one that grows with the pixels
template <Id I> constexpr double sizeShare(double pix) { return priors<I, 2>()[0] + priors<I, 2>()[1] * pix; }
// VFG's batch at multiplier m; quality 0 Low, 1 Medium, 2 High
template <class C> double vfgMs(const C& c, int quality, int m, double pix)
{
    if (m < 2) return 0;
    const size_t i = size_t(std::min(m - 2, int(kMaxPoints) - 1));
    return (quality >= 2 ? c.vfgHigh[i] : quality <= 0 ? c.vfgMedium[i] * c.vfgLowShare : c.vfgMedium[i]) * sizeShare<Id::VfgSize>(pix) * c.card;
}
// RTX VSR's table for a style (settings.h VsrStyle: 1 high bitrate, 2 streaming, else standard) and its cost at level 1 to 4, before the card factor
template <class C> const std::array<double, 4>& vsrTable(const C& c, int style) { return style == 1 ? c.vsrUpHb : style == 2 ? c.vsrUpSt : c.vsrUp; }
template <class C> double vsrMs(const C& c, const std::array<double, 4>& table, int level, double pix) { return level < 1 ? 0 : table[size_t(std::min(level, 4) - 1)] * pix * c.vsrP95; }

}  // namespace pm::costs
