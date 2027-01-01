// logic/auto/plan_costs.h - this run's costs: the copy of the priors (logic/auto/costs.h) that the plan counts with, what a measurement
// teaches it, and the running tier's slack. Pure: no OS call, GPU or clock. Apart from costs.h because it needs the method table
// (caps.h) and the graphics core reads costs.h without it; apart from plan_types.h because these are laws, not facts.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <set>
#include "../measure/robust.h"        // BySize
#include "../settings/settings.h"   // FgMethod, UpscaleTarget
#include "caps.h"                   // kFgKeys
#include "costs.h"
#include "portable_costs.h"         // GrainMs
#include "plan_types.h"             // Display, Running, the 1080p picture
#include "sizes.h"

namespace pm {

static_assert(int(UpscaleTarget::Screen) == 0 && int(UpscaleTarget::P1440) == 1 && int(UpscaleTarget::K4) == 1 + int(kTarget4k) && int(UpscaleTarget::K5) == int(kTargetRows), "sizes.h kTargets: the settings' order");

// Budget priors of line-art protection (compose on every generated frame, ms per generated frame at 4K) and of the sign
// FIND (ms per source frame at 4K work size); research s9: 1-2 ms per source frame at 8x 4K, 0.3-0.6 ms. The sign hold's
// is the default of Costs.signs4k until this GPU measured it (measure/frame_time.h signsMs).
inline constexpr costs::Live<costs::Id::LineArt4k> kLineArtMs4k{};

inline constexpr size_t kPfTiers = 3;   // PushFlow: Fast, Balanced, Quality
// This run's costs, ms per source frame at p95 for a 4K output: the priors (logic/auto/costs.h: one row each, with its
// source), refined by measurement (fgScale per method and quality, PushFlow's own speed test).
// A cost over the picture size from this PC's own measurements (SizeLawOf): a + b x size, inside the measured sizes only
inline constexpr int kSizeVsr = kFgKeys, kSizeLaws = kFgKeys + 1;   // one per frame generation key, RTX VSR's last
struct SizeLaw { double a = 0, b = 0, from = 0, to = 0; bool covers(double pix) const { return to > 0 && pix >= from && pix <= to; } };
struct Costs {
    // VFG batch per multiplier M = 2..16; Low is a share of Medium
    std::array<double, costs::kMaxPoints> vfgMedium, vfgHigh;
    double vfgLowShare;
    // DLSS-G with FidelityFX flow: flow + refine per source frame, then per generated frame; FG Lite's share of the latter
    // (fgScale[kKeyDlssgLite] measures it)
    double dlssgFlow, dlssgPerFrame, dlssgLiteShare;
    // HelixSR frame generation (FidelityFX frame interpolation + its own work): the 2x frame about FSR FG's cost, then this share of it
    double helixNextShare;
    // PushFlow: first generated frame of a pair, each further one; Fast, Balanced, Quality
    std::array<double, kPfTiers> pfFirst, pfNext;
    bool pfBenched = false;                         // measured on this card (already absolute): learned_costs.h LoadCard
    // PushFlow above 4x (flow once): each frame of a pair after the first is a rebuild from
    // the grids alone; the speed test measures it per tier (PfRebuild*, pfRebuildBenched) and fgScale learns the rest
    std::array<double, kPfTiers> pfRebuild;
    bool pfRebuildBenched = false;
    double fsrFg;   // FSR 3.1 FG 2x incl. FidelityFX flow
    double fsr4Fg = 0;   // FSR 4's frame generation, beside our flow (dlssgFlow); 0: not on this card
    // NVOF FG 2x: NVIDIA's optical-flow engine (fixed time per source frame, off the shaders) + FSR 3.1's interpolation without its own flow
    double nvofEngine, nvofInterpShare;
    double frc;   // AMD FRC 2x
    // Intel VPL AI frame interpolation: ms per source frame at 1080p 2x (an estimate for Arc until its self-test measured it;
    // then that number, absolute), per further generated frame the same again, with the output pixels
    double vplFi; bool vplMeasured = false;
    // Intel VSR (the driver's video processor super resolution): ms for a 4K output
    double ivsrSr; bool ivsrMeasured = false;
    double ivsrScale = 1.0; bool learnedIvsr = false;   // learned measured/prior ratio (pushcore's srMs while it runs)
    // Intel XeSS frame generation (headless swap chain): the graph's flow + refine per source frame (as DLSS-G's), XeFG's
    // interpolation per generated frame at 4K (estimate for Arc with the card factor; learned through fgScale)
    double xefgFlow, xefgPerFrame; bool xefgMeasured = false;   // measured: per frame absolute (the self-test)
    // Intel XeSS SR (temporal, XMX on Arc): ms for a 4K output, learned ratio
    double xessSr; bool xessMeasured = false;
    double xessScale = 1.0; bool learnedXess = false;
    std::array<double, 4> vsrUp;       // RTX VSR by level: standard
    std::array<double, 4> vsrUpHb;  // VFX "high bitrate"
    std::array<double, 4> vsrUpSt;    // VFX "streaming"
    std::array<double, 4> vsrAr;       // 4K -> 4K artifact reduction
    double dlssSr, fsrSr, nisSr;   // DLSS SR, FSR upscale incl. its flow, NIS; the learned ratio of each
    double dlssScale = 1.0, fsrScale = 1.0, nisScale = 1.0; bool learnedDlss = false, learnedFsr = false, learnedNis = false;
    double hlxFsrShare;   // FSR where it runs as FSR 4's network in compute shaders (kCapHlxFsr4), over fsrSr
    double deband1080;   // deband pass at 1080p (medium), p95
    double vsrP95;
    double base4k;   // colour, conversion, upload (whole graph minus stages)
    double signs4k;                                // the sign hold (the subtitle pass over the whole picture) at 4K: prior, then measured
    // Work no law of the size is known of (SizedMs): the first estimate at 4K; what was measured here, ms by picture size / 4K, the newest of them and whether there is one; whether its
    // time is the processor's; asks: of those sizes, the ones a new film asks again: its time counts, but it is no verdict yet (Judged)
    struct Sized { double at4k = 0; std::map<double, double> at; double ms = 0; bool learned = false, processor = false; std::set<double> asks; };
    bool grainByHand = true;   // false: a default switched it on, where the settings cannot say so (TakeGrain)
    Sized seen;               // Colour vision assist where a host's engine or the processor lays it, per shown picture: a figure of its size (vision4k: the core's, or a first estimate)
    Sized grain, grainBack;   // film grain removal, per source picture, the whole stage on the picture as it comes; grain put back, per shown picture (no figure of its own yet: the pass most like it)
    double nrMs;   // Neural Rendering p95 at 1080p: this card's first figure until measured
    double nrPriorMs; bool nrMeasured;   // that first figure, and whether it is a measurement: then a learned value never plans below it
    // W4c: NR measured per processed megapixel, by work-size class (kNrCostClassMpx) and temporal flag ([class][temporal]);
    // the old learned "NrMs" counts as the 1080p temporal-off class (NrPlanMs)
    double nrPerMpx[4][2] = {};
    bool nrLearnedAt[4][2] = {};
    // W4e: the work size (Mpx) each nrPerMpx value was measured at (0 = unknown, an older key: the class representative)
    double nrAtMpx[4][2] = {};
    double hdr4k;   // RTX Video HDR at 4K
    double itm4k;   // PushMPC's inverse tone map in the filter
    double vision4k;   // Colour vision assist over one shown picture, whoever draws it
    // The renderer's work per SHOWN frame at 4K (MPC Video Renderer): its HDR to SDR tone map, the desktop composition of a window
    double rendererTm4k, compose4k;
    double coreTm4k;   // PushMPC's tone map at ingress (PushFPS BT.2390), per source frame
    double guardScore;    // the cut guard's own test per source frame
    double card = 1.0;                              // the card against an RTX 5090, by its name (or measured, ApplyMeasuredCard)
    double srcPix = 0;                              // the film's picture / 4K, for what takes as long as its input is large (costs.h vsrMs); 0: not known
    bool cardMeasured = false;                      // card comes from this GPU's own speed test, not the name table
    double vsrScale = 1.0;                          // learned measured/prior ratio for VSR
    double vsrWaitMs = 0;                           // > 0: it runs in a helper's process and each picture waits so long for it, at every level (learned_costs.h Waits)
    double srAbove;                                 // supersampling against the plain pass
    double srWayScale[2] = { 1, 1 }; bool learnedSrWay[2] = {};   // ... for two steps and for supersampling (SrCost), over the plain pass's
    SizeLaw sizeLaw[kSizeLaws] = {};                // where set: the ratio by picture size, in place of the one value (fgScale per key, vsrScale last)
    double fgScale[kFgKeys] = { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 };   // learned measured/prior ratio per method and quality
    bool fgLearned[kFgKeys] = {};
    bool learnedVsr = false, learnedNr = false, learnedHdr = false, learnedDeband = false;
    bool learnedBase = false;                       // base4k from the measured graph minus its stages (LearnCosts)
    bool learnedSigns = false;                      // signs4k measured: the sign hold's own time (measure/frame_time.h signsMs)
    // anime upscalers (anime_sr.h): measured ms per input megapixel on this card per model (< 0 = not yet)
    double animeSrLearned[11] = { -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 };

    std::array<double, size_t(costs::Id::Count)> off{};   // how many times a first estimate may be off on this card (first_costs.h); a measured one counts as it is

    Costs() : Costs(first::Current().base) {}
    // a card's first estimates (caps.h FirstCostsOf)
    explicit Costs(const first::Base& b) : card(b.card), off(b.off)
    {
        using costs::Id;
        const auto take = [&](Id id, double* to) { std::copy_n(b.ms[size_t(id)].begin(), first::kIds[size_t(id)].n, to); };
        take(Id::VfgMedium, vfgMedium.data());
        take(Id::VfgHigh, vfgHigh.data());
        take(Id::PfFirst, pfFirst.data());
        take(Id::PfNext, pfNext.data());
        take(Id::PfRebuild, pfRebuild.data());
        take(Id::VsrStandard, vsrUp.data());
        take(Id::VsrHighBitrate, vsrUpHb.data());
        take(Id::VsrStreaming, vsrUpSt.data());
        take(Id::VsrArtifact, vsrAr.data());
        take(Id::VfgLowShare, &vfgLowShare);
        take(Id::DlssgFlow, &dlssgFlow);
        take(Id::DlssgPerFrame, &dlssgPerFrame);
        take(Id::DlssgLiteShare, &dlssgLiteShare);
        take(Id::HelixNextShare, &helixNextShare);
        take(Id::FsrFg, &fsrFg);
        take(Id::NvofEngine, &nvofEngine);
        take(Id::NvofInterpShare, &nvofInterpShare);
        take(Id::AmdFrc, &frc);
        take(Id::VplFi, &vplFi);
        take(Id::IntelVsr, &ivsrSr);
        take(Id::XefgFlow, &xefgFlow);
        take(Id::XefgPerFrame, &xefgPerFrame);
        take(Id::XessSr, &xessSr);
        take(Id::DlssSr, &dlssSr);
        take(Id::FsrSr, &fsrSr);
        take(Id::HlxFsrShare, &hlxFsrShare);
        take(Id::SrAbove, &srAbove);
        take(Id::NisSr, &nisSr);
        take(Id::Deband1080, &deband1080);
        take(Id::VsrP95, &vsrP95);
        take(Id::Base4k, &base4k);
        take(Id::Nr, &nrMs); nrPriorMs = nrMs; nrMeasured = b.measured[size_t(Id::Nr)];
        take(Id::Hdr4k, &hdr4k);
        take(Id::Itm4k, &itm4k); grainBack.at4k = itm4k;
        take(Id::Vision4k, &vision4k); seen.at4k = vision4k;
        take(Id::RendererToneMap4k, &rendererTm4k);
        take(Id::Compose4k, &compose4k);
        take(Id::CoreToneMap4k, &coreTm4k);
        take(Id::GuardScore, &guardScore);
        take(Id::Signs4k, &signs4k);
        take(Id::Grain4k, &grain.at4k);
        take(Id::Fsr4Fg, &fsr4Fg);
    }
};
// P597 (B): with rung 2 loaded, the RUNNING VFG tier (q >= 1, multipliers up to the running one) is costed in the tier /
// multiplier choice at the fast model's per-pair cost (q-1): rung 2 carries an overrun live, so Auto does not swap to a
// q-1 graph at the same multiplier. P603: on both presets (Prefer visuals too: P603 R3, running High 4x over budget keeps
// High 4x at the same VSR level where the gated rule stepped to 3x); the swap behind it after 10 s is Rung2SwapLatch. The VSR
// fill, the quality upgrade and the predicted plan stay on the true cost (else the fill takes the room and rung 2 never leaves).
inline bool Rung2Carries(const Running& c, FgMethod m, int q, int mm)
{
    return c.rung2Loaded && m == FgMethod::Vfg && c.fgRunningMethod == int(FgMethod::Vfg) && q >= 1 && q == c.fgRunningQ && mm >= 2 && mm <= c.fgRunningMult;
}
// P583 (design notes-p579 3E): Auto's memory of the running FG tier. A candidate that LOWERS the running FG quality must beat
// it by more than kTierHoldMs: the running (method, quality) gets that much more budget at multipliers up to the running one
// (a hold over the budget). Raises get no slack (they keep the 5 % spare). How much: a first estimate, the user's to change (first_costs.json CostDrift)
inline constexpr costs::Live<costs::Id::CostDrift> kTierHoldMs{};
// The graph's measured rest (measure/frame_time.h restMs: the graph's own work minus the stages timed beside it) as base4k is kept: ms at 4K per
// card factor, without the cut guard, which Decide counts apart. The deband is not in it: its pass runs on the source, beside the graph.
inline double Rest4k(const Costs& c, double restMs, int multiplier, double pix)
{
    const double guard = multiplier >= 2 ? c.guardScore * c.card : 0.0;
    return (restMs - guard) / std::max(1e-3, pix * c.card);
}
// What a measured time may teach, ms at 4K: the sign hold's stored floor (a learned value must be > 0: "no measurable cost"), the graph's rest
inline constexpr double kSigns4kMin = 0.01, kBase4kMin = 0.2, kRestMax = 20.0;

// ------------------------------------------------------------------------------------------------ the laws (the shared ones: costs.h)
inline double DebandCost(const Costs& c, int strength, uint32_t w, uint32_t h)
{
    const auto kOfMedium = costs::priors<costs::Id::DebandShare, 4>();
    return c.deband1080 * kOfMedium[size_t(std::clamp(strength, 0, int(kOfMedium.size()) - 1))] * double(w) * double(h) / (double(kFullHdW) * kFullHdH);
}
// Much of removal takes the same time whatever the size (its searches at the small levels), and a size may leave steps out: only a figure of this very size is a measured
// one. Beside it the other sizes measured here say something (robust.h BySize), else the first estimate by the pixels: estimates both
inline bool Measured(const Costs::Sized& s, uint32_t w, uint32_t h) { return s.at.contains(Pix(w, h)); }
// Whether that figure may take it off. Once off no film measures it, so it needs what every other method has before it stays out: the lowest of three separate runs with
// this driver (measure::kFilmsKept), the last of them quiet. Until then each film runs it, and what this film itself measured is a verdict for this film (core_film.h)
inline bool Judged(const Costs::Sized& s, uint32_t w, uint32_t h) { return Measured(s, w, h) && !s.asks.contains(Pix(w, h)); }
inline double SizedMs(const Costs::Sized& s, double card, uint32_t w, uint32_t h)
{
    const double pix = Pix(w, h); const auto own = s.at.find(pix); if (own != s.at.end()) return own->second;
    const double others = measure::BySize(s.at, pix); return others > 0 ? others : s.at4k * pix * card;
}
inline double GrainCost(const Costs& c, uint32_t w, uint32_t h) { return SizedMs(c.grain, c.card, w, h); }
// Film grain removal is the user's own wish and a picture without it is whole: where its time on this PC is more than is left of what Auto may use of a picture's
// time, it goes off instead of dropping pictures. A first estimate never takes it off: it runs, and is measured. The one rule of every engine, and of putting the grain back
inline bool GrainFits(double ms, bool judged, double leftMs) { return !judged || ms <= leftMs; }
// ... and as an engine without the Windows core has it: its stage was judged when it opened, so here it only takes its room
// w, h: the film's picture; out: the finished one, over which it is put back
inline void TakeGrain(const GrainMs& g, Settings& s, Costs& c, uint32_t w, uint32_t h, Extent out)
{
    if (!(g.ms > 0)) return;
    const auto take = [&](Costs::Sized& to, costs::Id id, double pix, double ms, double off, bool processor) { to = { ms / std::max(1e-9, pix * c.card) }; to.processor = processor; c.off[size_t(id)] = off; };
    s.grainRemoval = 1; c.grainByHand = g.byHand; take(c.grain, costs::Id::Grain4k, Pix(w, h), g.ms, g.off, g.processor);
    s.grainRestore = g.back.ms > 0; if (s.grainRestore) take(c.grainBack, costs::Id::Itm4k, Pix(out.w, out.h), g.back.ms, g.back.off, g.back.processor);
}
// The prior (before fgScale): p95 GPU ms per source frame of the frame generation group at multiplier m, pix = output pixels / 4K
inline double FgPrior(const Costs& c, FgMethod method, int quality, int m, double pix)
{
    if (m < 2) return 0;
    switch (method) {
    case FgMethod::Vfg: return costs::vfgMs(c, quality, m, pix);
    case FgMethod::Dlssg: return (c.dlssgFlow * pix + c.dlssgPerFrame * (quality == kDlssgLiteQ ? c.dlssgLiteShare : 1.0) * (m - 1) * costs::sizeShare<costs::Id::VfgSize>(pix)) * c.card;
    case FgMethod::PushFlow: {
        const int t = std::clamp(quality, 0, 2);
        // up to 4x a network run per frame; above, flow once: the first frame of the pair, then a rebuild per further frame
        // (a speed test without the rebuild: its prior scaled by the measured card)
        const double rebuild = c.pfRebuild[t] * (c.pfBenched && !c.pfRebuildBenched ? c.card : 1.0);
        const double v = m <= kPushFlowOnceAbove ? c.pfFirst[t] + c.pfNext[t] * (m - 2) : c.pfFirst[t] + rebuild * (m - 2);
        return v * costs::sizeShare<costs::Id::PfSize>(pix) * (c.pfBenched ? 1.0 : c.card);
    }
    case FgMethod::Fsr: return (c.fsr4Fg > 0 ? c.dlssgFlow + c.fsr4Fg : c.fsrFg) * pix * c.card;
    case FgMethod::AmdFrc: return c.frc * pix * c.card;
    case FgMethod::Nvof: return c.nvofEngine + c.fsrFg * c.nvofInterpShare * pix * c.card;
    case FgMethod::Vpl: return c.vplFi * (pix / Pix(kFullHdW, kFullHdH)) * (m - 1) * (c.vplMeasured ? 1.0 : c.card);
    case FgMethod::XeFg: return (c.xefgFlow * c.card + c.xefgPerFrame * (m - 1) * (c.xefgMeasured ? 1.0 : c.card)) * pix;
    case FgMethod::HelixFg: return c.fsrFg * pix * c.card * (1.0 + c.helixNextShare * (m - 2));
    default: return 0;
    }
}
// ---- a cost by picture size: the prior's own shape over the size, 1 = nothing known. Frame generation at 2x: the ratio is one per
// key whatever the multiplier; RTX VSR grows with the pixels
inline double SizeShape(const Costs& c, int key, double pix)
{
    if (key == kSizeVsr) return pix;
    for (int m = 1; m < int(std::size(kFgFacts)); ++m) {   // the method and quality this key is for
        const int q = kFgFacts[m].core ? key - kFgFacts[m].key : key == kKeyDlssgLite ? kDlssgLiteQ : 0;
        if (FgKeyOf(FgMethod(m), q) == key) return FgPrior(c, FgMethod(m), q, 2, pix);
    }
    return 0;
}
// The law over the measured sizes (ratio against the prior at each), in the prior's ms. It counts only when the fit has an error of
// its own (robust.h scaleDefined: more than three sizes) and, each size left out once, its worst miss is smaller than the one value's
inline SizeLaw SizeLawOf(const Costs& c, int key, const std::vector<costs::Sample>& ratios, double one)
{
    std::vector<costs::Sample> s;
    for (const auto& r : ratios) s.push_back({ r.workMpx, r.ms * SizeShape(c, key, r.workMpx) });
    const measure::AffineFit fit = costs::StageLaw::from(s).fit;
    if (!fit.scaleDefined) return {};
    measure::ResidualScorer law, now;
    for (size_t i = 0; i < s.size(); ++i) {
        auto rest = s; rest.erase(rest.begin() + int(i));
        law.add(s[i].ms, costs::StageLaw::from(rest).predict(s[i].workMpx).ms, false);
        now.add(s[i].ms, one * SizeShape(c, key, s[i].workMpx), false);
    }
    const auto worst = [](const measure::ResidualScorer& r) { return std::max(std::fabs(r.lawQuantile(0)), std::fabs(r.lawQuantile(1))); };
    return worst(law) < worst(now) ? SizeLaw{ fit.a, fit.b, fit.xMin, fit.xMax } : SizeLaw{};
}
// what this PC's measurements say a cost is against its prior at this size
inline double RatioAt(const Costs& c, int key, double one, double pix)
{
    const SizeLaw& l = c.sizeLaw[key];
    if (key == kSizeVsr) pix = costs::vsrWork(c, pix);   // its sizes are its work
    const double shape = l.covers(pix) ? SizeShape(c, key, pix) : 0;
    return shape > 0 ? std::max(0.0, l.a + l.b * pix) / shape : one;
}
// the running graph measures this cost now: the one value goes on from what the law says of this size, and the law is done
inline void TakeSize(Costs& c, int key, double& one, double pix) { one = RatioAt(c, key, one, pix); c.sizeLaw[key] = {}; }
inline double FgCost(const Costs& c, FgMethod method, int quality, int m, double pix)
{
    const int k = FgKeyOf(method, quality);
    return FgPrior(c, method, quality, m, pix) * RatioAt(c, k, c.fgScale[k], pix);
}
// the figure a method's cost stands on, and whether this PC has measured it
inline costs::Id FgIdOf(const Costs& c, FgMethod m, int quality)
{
    using costs::Id;
    switch (m) {
    case FgMethod::Vfg: return quality >= 2 ? Id::VfgHigh : Id::VfgMedium;
    case FgMethod::Dlssg: return Id::DlssgPerFrame;
    case FgMethod::PushFlow: return Id::PfFirst;
    case FgMethod::AmdFrc: return Id::AmdFrc;
    case FgMethod::Nvof: return Id::NvofEngine;
    case FgMethod::Vpl: return Id::VplFi;
    case FgMethod::XeFg: return Id::XefgPerFrame;
    default: return m == FgMethod::Fsr && c.fsr4Fg > 0 ? Id::Fsr4Fg : Id::FsrFg;
    }
}
inline bool FgMeasured(const Costs& c, FgMethod m, int quality)
{
    const int k = FgKeyOf(m, quality);
    return c.fgLearned[k] || c.sizeLaw[k].to > 0 || (m == FgMethod::PushFlow && c.pfBenched) || (m == FgMethod::Vpl && c.vplMeasured) || (m == FgMethod::XeFg && c.xefgMeasured);
}
// The renderer's work per source frame interval for m shown frames of pixShow (/ 4K): its HDR to SDR tone map unless
// PushMPC tone-maps (then PushMPC's own pass once per source frame of pixSrc), and the desktop composition of a window.
inline double ShowCost(const Costs& c, const Display& d, bool hdrToSdr, bool coreTm, int m, double pixShow, double pixSrc)
{
    const int shown = std::max(1, m);
    double ms = d.fullscreen ? 0.0 : c.compose4k * pixShow * shown;
    if (hdrToSdr) ms += coreTm ? c.coreTm4k * pixSrc : c.rendererTm4k * pixShow * shown;
    return ms * c.card;
}
// HDR to SDR Auto: PushMPC's tone map when it costs less than the renderer's at m shown frames per source frame
inline bool CoreToneMapCheaper(const Costs& c, int m, double pixShow, double pixSrc)
{
    return c.coreTm4k * pixSrc < c.rendererTm4k * pixShow * std::max(1, m);
}
// The card factor measured: PushFlow's Balanced tier, run here (learned_costs.h LoadCard), is this GPU's shader + ML throughput; its first frame at 4K
// against the RTX 5090's replaces the name table's guess (CardFactor).
inline constexpr double kCardMin = 0.25, kCardMax = 80.0;
inline bool ApplyMeasuredCard(Costs& c)
{
    if (!c.pfBenched || c.pfFirst[1] <= 0) return false;
    c.card = std::clamp(c.pfFirst[1] / Costs{}.pfFirst[1], kCardMin, kCardMax);
    return c.cardMeasured = true;
}

} // namespace pm
