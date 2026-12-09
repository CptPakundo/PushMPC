// logic/auto/plan_costs.h - this run's costs: the copy of the priors (logic/auto/costs.h) that the plan counts with, what a measurement
// teaches it, and the running tier's slack. Pure: no OS call, GPU or clock. Apart from costs.h because it needs the method table
// (caps.h) and the graphics core reads costs.h without it; apart from plan_types.h because these are laws, not facts.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include "../settings/settings.h"   // FgMethod, UpscaleTarget
#include "caps.h"                   // kFgKeys
#include "costs.h"
#include "plan_types.h"             // Display, the 1080p picture
#include "sizes.h"

namespace pm {

static_assert(int(UpscaleTarget::Screen) == 0 && int(UpscaleTarget::P1440) == 1 && int(UpscaleTarget::K4) == 1 + int(kTarget4k) && int(UpscaleTarget::K5) == int(kTargetRows), "sizes.h kTargets: the settings' order");

// Budget priors of line-art protection (compose on every generated frame, ms per generated frame at 4K) and of the sign
// FIND (ms per source frame at 4K work size); research s9: 1-2 ms per source frame at 8x 4K, 0.3-0.6 ms. The sign hold's
// is the default of Costs.signs4k until this GPU measured it (round 12b, LearnRest).
inline constexpr double kLineArtMs4k = costs::prior<costs::Id::LineArt4k>(), kSignsMs4k = costs::prior<costs::Id::Signs4k>();

inline constexpr size_t kPfTiers = 3;   // PushFlow: Fast, Balanced, Quality
// This run's costs, ms per source frame at p95 for a 4K output: the priors (logic/auto/costs.h: one row each, with its
// source), refined by measurement (fgScale per method and quality, PushFlow's own speed test).
struct Costs {
    // VFG batch per multiplier M = 2..16; Low is a share of Medium
    std::array<double, costs::kMaxPoints> vfgMedium = costs::priors<costs::Id::VfgMedium, costs::kMaxPoints>(), vfgHigh = costs::priors<costs::Id::VfgHigh, costs::kMaxPoints>();
    double vfgLowShare = costs::prior<costs::Id::VfgLowShare>();
    // DLSS-G with FidelityFX flow: flow + refine per source frame, then per generated frame; FG Lite's share of the latter
    // (fgScale[kKeyDlssgLite] measures it)
    double dlssgFlow = costs::prior<costs::Id::DlssgFlow>(), dlssgPerFrame = costs::prior<costs::Id::DlssgPerFrame>(), dlssgLiteShare = costs::prior<costs::Id::DlssgLiteShare>();
    // HelixSR frame generation (FidelityFX frame interpolation + its own work): the 2x frame about FSR FG's cost, then this share of it
    double helixNextShare = costs::prior<costs::Id::HelixNextShare>();
    // PushFlow: first generated frame of a pair, each further one; Fast, Balanced, Quality
    std::array<double, kPfTiers> pfFirst = costs::priors<costs::Id::PfFirst, kPfTiers>(), pfNext = costs::priors<costs::Id::PfNext, kPfTiers>();
    bool pfBenched = false;                         // replaced by PushFlowBench on this card (already absolute)
    // PushFlow above 4x (flow once, PUSHCORE_FEATURE_PUSHFLOW16): each frame of a pair after the first is a rebuild from
    // the grids alone; the speed test measures it per tier (PfRebuild*, pfRebuildBenched) and fgScale learns the rest
    std::array<double, kPfTiers> pfRebuild = costs::priors<costs::Id::PfRebuild, kPfTiers>();
    bool pfRebuildBenched = false;
    double fsrFg = costs::prior<costs::Id::FsrFg>();   // FSR 3.1 FG 2x incl. FidelityFX flow
    // NVOF FG 2x: NVIDIA's optical-flow engine (fixed time per source frame, off the shaders; Turing's NVOFA about half
    // the speed of Ampere+'s) + FSR 3.1's interpolation without its own flow
    double nvofEngine = costs::prior<costs::Id::NvofEngine>(), nvofInterpShare = costs::prior<costs::Id::NvofInterpShare>();
    bool nvofTuring = false;                        // set by Decide for RTX 20 / GTX 16
    double frc = costs::prior<costs::Id::AmdFrc>();   // AMD FRC 2x
    // Intel VPL AI frame interpolation: ms per source frame at 1080p 2x (an estimate for Arc until its self-test measured it;
    // then that number, absolute), per further generated frame the same again, with the output pixels
    double vplFi = costs::prior<costs::Id::VplFi>(); bool vplMeasured = false;
    // Intel VSR (the driver's video processor super resolution): ms for a 4K output
    double ivsrSr = costs::prior<costs::Id::IntelVsr>(); bool ivsrMeasured = false;
    double ivsrScale = 1.0; bool learnedIvsr = false;   // learned measured/prior ratio (pushcore's srMs while it runs)
    // Intel XeSS frame generation (headless swap chain): the graph's flow + refine per source frame (as DLSS-G's), XeFG's
    // interpolation per generated frame at 4K (estimate for Arc with the card factor; learned through fgScale)
    double xefgFlow = costs::prior<costs::Id::XefgFlow>(), xefgPerFrame = costs::prior<costs::Id::XefgPerFrame>(); bool xefgMeasured = false;   // measured: per frame absolute (the self-test)
    // Intel XeSS SR (temporal, XMX on Arc): ms for a 4K output, learned ratio
    double xessSr = costs::prior<costs::Id::XessSr>(); bool xessMeasured = false;
    double xessScale = 1.0; bool learnedXess = false;
    std::array<double, 4> vsrUp = costs::priors<costs::Id::VsrStandard, 4>();       // RTX VSR by level: standard
    std::array<double, 4> vsrUpHb = costs::priors<costs::Id::VsrHighBitrate, 4>();  // VFX "high bitrate"
    std::array<double, 4> vsrUpSt = costs::priors<costs::Id::VsrStreaming, 4>();    // VFX "streaming"
    std::array<double, 4> vsrAr = costs::priors<costs::Id::VsrArtifact, 4>();       // 4K -> 4K artifact reduction
    double fsrSr = costs::prior<costs::Id::FsrSr>(), nisSr = costs::prior<costs::Id::NisSr>();   // FSR upscale incl. its flow, NIS
    double deband1080 = costs::prior<costs::Id::Deband1080>();   // deband pass at 1080p (medium), p95
    double vsrP95 = costs::prior<costs::Id::VsrP95>();
    double base4k = costs::prior<costs::Id::Base4k>();   // colour, conversion, upload (whole graph minus stages)
    double signs4k = kSignsMs4k;                    // the sign hold (the subtitle pass over the whole picture) at 4K: prior, then measured (LearnRest)
    double nrMs = costs::prior<costs::Id::Nr>();   // Neural Rendering p95 (prior; per family below until measured)
    // W4c: NR measured per processed megapixel, by work-size class (kNrCostClassMpx) and temporal flag ([class][temporal]);
    // the old learned "NrMs" counts as the 1080p temporal-off class (NrPlanMs)
    double nrPerMpx[4][2] = {};
    bool nrLearnedAt[4][2] = {};
    // W4e: the work size (Mpx) each nrPerMpx value was measured at (0 = unknown, an older key: the class representative)
    double nrAtMpx[4][2] = {};
    double hdr4k = costs::prior<costs::Id::Hdr4k>();   // RTX Video HDR at 4K
    double itm4k = costs::prior<costs::Id::Itm4k>();   // PushMPC's inverse tone map in the filter
    // The renderer's work per SHOWN frame at 4K (MPC Video Renderer): its HDR to SDR tone map, the desktop composition of a window
    double rendererTm4k = costs::prior<costs::Id::RendererToneMap4k>(), compose4k = costs::prior<costs::Id::Compose4k>();
    double coreTm4k = costs::prior<costs::Id::CoreToneMap4k>();   // PushMPC's tone map at ingress (PushFPS BT.2390), per source frame
    double guardScore = costs::prior<costs::Id::GuardScore>();    // the cut guard's own test per source frame
    double guardFlow = costs::prior<costs::Id::GuardFlow>();      // the cut guard's NVOF pass per source frame
    double card = 1.0;                              // CardFactor for the priors (or the measured one, ApplyMeasuredCard)
    bool cardMeasured = false;                      // card comes from this GPU's own speed test, not the name table
    double vsrScale = 1.0;                          // learned measured/prior ratio for VSR
    double fgScale[kFgKeys] = { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 };   // learned measured/prior ratio per method and quality
    bool fgLearned[kFgKeys] = {};
    bool learnedVsr = false, learnedNr = false, learnedHdr = false, learnedDeband = false;
    bool learnedBase = false;                       // base4k from the measured graph minus its stages (LearnCosts)
    bool learnedSigns = false;                      // signs4k measured (LearnRest): the graph's rest minus base4k while the sign hold runs
    // anime upscalers (PushMpcAnimeSr.h): measured ms per input megapixel on this card per model (< 0 = not yet)
    double animeSrLearned[11] = { -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 };
    double animeSrMs = 0;                           // set by Decide: the chosen anime upscaler's cost a frame
    // ---- NOT COSTS: facts of the running graph and the ladder, down to the end. They go to the stepper's State (step a02-4).
    // the running graph's cut guard for Decide's hysteresis (1 with optical flow, 0 scene score only, -1 no
    // graph or no frame generation). Set by the caller from the applied settings; never learned or saved.
    int guardFlowRunning = -1;
    // P583 (E): the running graph's frame generation for Decide's tier hysteresis (TierHoldMs): method
    // (FgMethod as int, 0 = none), quality (as Choice::fgQuality), built multiplier. Set by the caller from the applied
    // settings; never learned or saved. Unset (0 / -1 / 0) = no running tier: Decide as before.
    int fgRunningMethod = 0, fgRunningQ = -1, fgRunningMult = 0;
    // P597 (design notes-p579 3B): the running VFG graph has rung 2 (the fast model, quality-1 per pair, live)
    // loaded. Set by the caller from the ladder's availability; never learned or saved. False = Decide as before.
    bool rung2Loaded = false;
    // P676 (B1): the FG ladder's per-frame-cost cap on Auto's own upscaler choices (runtime only, never learned or
    // saved). Nested codes, larger = cheaper: 1 = Auto's anime upscaler off (the driver / shader upscaler instead), 2..4 = also
    // RTX VSR level at most 3..1 (clamped at the fill, after frame generation is planned), 5 = also Auto's deband off (P801, the
    // last rung; after frame generation is planned). Pinned values ignore it. 0 = no cap.
    int ladderUpCap = 0;
    // CAD-23 (orchestrator (a)): the FG ladder half's k while its cap is on and the P603/P607 latch holds (runtime only, never
    // learned or saved). Auto's multiplier pick never goes below it (the half already IS the multiplier rung; the rest is per-frame cost).
    // Pinned multipliers ignore it. 0 = none.
    int ladderFloor = 0;
    // NRS7: the running graph's NR work size (PushCoreSettings.nrSize, -1 = no NR running / unknown). Set by the caller
    // from the applied settings (SetRunningTier); never learned or saved. Decide's NR-size step (NR priority Performance) needs
    // kNrSizeUpSpareMs more to plan a size above it, with no FG tier hold and no margin waiver (so a raise does not bounce).
    int nrRunningSize = -1;
};
// P597 (B): with rung 2 loaded, the RUNNING VFG tier (q >= 1, multipliers up to the running one) is costed in the tier /
// multiplier choice at the fast model's per-pair cost (q-1): rung 2 carries an overrun live, so Auto does not swap to a
// q-1 graph at the same multiplier. P603: on both presets (Prefer visuals too: P603 R3, running High 4x over budget keeps
// High 4x at the same VSR level where the gated rule stepped to 3x); the swap behind it after 10 s is Rung2SwapLatch. The VSR
// fill, the quality upgrade and the predicted plan stay on the true cost (else the fill takes the room and rung 2 never leaves).
inline bool Rung2Carries(const Costs& c, FgMethod m, int q, int mm)
{
    return c.rung2Loaded && m == FgMethod::Vfg && c.fgRunningMethod == int(FgMethod::Vfg) && q >= 1 && q == c.fgRunningQ && mm >= 2 && mm <= c.fgRunningMult;
}
// P583 (design notes-p579 3E): Auto's memory of the running FG tier. A candidate that LOWERS the running FG quality must beat
// it by more than kTierHoldMs: the running (method, quality) gets that much more budget at multipliers up to the running one
// (the cut guard's kGuardFlowHoldMs idiom). Raises get no slack (they keep the 5 % spare). 1.5 ms: the 12-06 logs showed
// Medium 8x predicted 27.3-28.1 of 28.4 ms with sub-ms row-to-row drift of the learned terms (a knife edge of <= 0.8 ms);
// 1.5 ms covers about twice that and is about 5 % of that budget. From logs + replay, not from a perf number on this PC.
constexpr double kTierHoldMs = 1.5;
// the running graph's FG tier (method, quality, multiplier up to the running one): TierHoldMs' slack and the NR margin's waiver
inline bool IsRunningTier(const Costs& c, FgMethod m, int q, int mm)
{
    if (c.fgRunningMethod == 0 || c.fgRunningQ < 0 || c.fgRunningMult < 2) return false;
    return int(m) == c.fgRunningMethod && q == c.fgRunningQ && mm <= c.fgRunningMult;
}
inline double TierHoldMs(const Costs& c, FgMethod m, int q, int mm) { return IsRunningTier(c, m, q, mm) ? kTierHoldMs : 0.0; }
// Round 12b: what the graph's measured rest (its span minus the timed stages, the cut guard and deband; ms at 4K per card
// factor, as base4k is kept) teaches. The sign hold (PUSHCORE_HOLD_SIGNS: the subtitle pass over the whole picture) runs
// inside that rest, and Decide counts it apart (signs4k), so:
//   - sign hold off: the rest is base4k (as before);
//   - sign hold on: base4k is left alone and the rest minus base4k is signs4k. Before, the sign hold's cost went into
//     base4k (window 9, F2L: "unstaged" 0.45 -> 2.85 ms once it was on), Decide added the sign-hold prior on top, and the
//     inflated base4k was saved and used for every video.
// The base it is measured against: base4k when this session measured it with the sign hold off (baseThisSession), else
// the prior: a stored base4k may still hold a sign hold's cost from before this rule (it would leave signs4k near 0).
// Smoothed as the other learned costs (the first value taken, then halfway to each new one; a stored value counts as
// the first). Returns what it learned.
enum class RestLearned { None, Base, Signs };
inline constexpr double kSigns4kMin = 0.01;   // the stored floor (a learned value must be > 0): "no measurable cost"
inline constexpr double kBase4kMin = 0.2, kRestMax = 20.0;   // what a measured rest may teach, ms at 4K
inline RestLearned LearnRest(Costs& c, double rest4k, bool signsRan, bool baseThisSession)
{
    if (!std::isfinite(rest4k)) return RestLearned::None;
    auto ema = [](double& v, double x) { v = v * 0.5 + x * 0.5; };
    if (!signsRan) {
        const double v = std::clamp(rest4k, kBase4kMin, kRestMax);
        if (!c.learnedBase) c.base4k = v; else ema(c.base4k, v);
        c.learnedBase = true;
        return RestLearned::Base;
    }
    const double ref = baseThisSession ? c.base4k : Costs{}.base4k;
    const double v = std::clamp(rest4k - ref, kSigns4kMin, kRestMax);
    if (!c.learnedSigns) c.signs4k = v; else ema(c.signs4k, v);
    c.learnedSigns = true;
    return RestLearned::Signs;
}

// ------------------------------------------------------------------------------------------------ the laws (the shared ones: costs.h)
inline double DebandCost(const Costs& c, int strength, uint32_t w, uint32_t h)
{
    constexpr auto kOfMedium = costs::priors<costs::Id::DebandStrength, 4>();
    return c.deband1080 * kOfMedium[size_t(std::clamp(strength, 0, int(kOfMedium.size()) - 1))] * double(w) * double(h) / (double(kFullHdW) * kFullHdH);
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
    case FgMethod::Fsr: return c.fsrFg * pix * c.card;
    case FgMethod::AmdFrc: return c.frc * pix * c.card;
    case FgMethod::Nvof: return c.nvofEngine * (c.nvofTuring ? 2.0 : 1.0) + c.fsrFg * c.nvofInterpShare * pix * c.card;
    case FgMethod::Vpl: return c.vplFi * (pix / Pix(kFullHdW, kFullHdH)) * (m - 1) * (c.vplMeasured ? 1.0 : c.card);
    case FgMethod::XeFg: return (c.xefgFlow * c.card + c.xefgPerFrame * (m - 1) * (c.xefgMeasured ? 1.0 : c.card)) * pix;
    case FgMethod::HelixFg: return c.fsrFg * pix * c.card * (1.0 + c.helixNextShare * (m - 2));
    default: return 0;
    }
}
inline double FgCost(const Costs& c, FgMethod method, int quality, int m, double pix)
{
    return FgPrior(c, method, quality, m, pix) * c.fgScale[FgKeyOf(method, quality)];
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
// The card factor measured: PushFlow's speed test (pushcore_pushFlowBench, once per card) is this GPU's shader + ML throughput at
// the real size; its Balanced first-frame p95 at 4K against the RTX 5090's replaces the name table's guess (CardFactor).
inline constexpr double kCardMin = 0.25, kCardMax = 80.0;
inline bool ApplyMeasuredCard(Costs& c)
{
    if (!c.pfBenched || c.pfFirst[1] <= 0) return false;
    c.card = std::clamp(c.pfFirst[1] / Costs{}.pfFirst[1], kCardMin, kCardMax);
    return c.cardMeasured = true;
}

} // namespace pm
