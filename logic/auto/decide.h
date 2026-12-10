// logic/auto/decide.h - PushMPC "Auto": the upgrade ladder. Pure: no OS call, GPU or clock; the host passes every fact in.
//
//  1. Frame generation first. The method by GPU family (RTX 50/40/30: NVIDIA VFG, then DLSS-G, PushFlow, FSR FG;
//     RTX 20: DLSS-G through the community port once its self-test passed, then PushFlow, NVOF FG, FSR FG; GTX: the same
//     port on GTX 16, then PushFlow, FSR FG; Radeon: PushFlow, then FSR FG (FSR 4 ML on RX 9000), then AMD FRC; Intel:
//     PushFlow, then FSR FG), the next one only when the method is not available on this GPU or cannot reach 2x
//     within the budget. The multiplier with the method's base quality (VFG Medium, PushFlow Balanced): the largest M
//     whose output fits the display (fps x M <= refresh x 1.02) and whose predicted p95 GPU cost fits the budget
//     (source interval x 0.85), with the upscaler at its lowest Auto level; among those the one with the shortest
//     longest on-screen hold, a tie going to the cadence-even one (refresh / (fps x M) within 2 % of a whole number;
//     every M while VRR is active), then to the larger ("highest that fits").
//  2. Then the upgrade to High (PushFlow: Quality) only if it fits at that SAME multiplier with at least 3 ms p95 to
//     spare. A multiplier step is never given up for it. The user's "FG quality" overrides this.
//  3. Then the rest of the budget goes to RTX VSR quality 1 -> 4. Frame generation is never lowered to raise VSR.
//  4. A source already at the output size gets no artifact reduction from Auto (measured no closer to the original);
//     the user's own level applies it.
//  5. Neural Rendering (DLSS 5 NR, setting CleanUp): never chosen by Auto. Off unless the user turns it on (it changes
//     the look of the picture and is very heavy); a stored legacy Auto is Off. When on, its cost (per family, then
//     measured) counts against the budget like every other stage.
//  6. SDR to HDR Auto: on when Windows HDR is on for the window's display and the source is SDR: RTX Video HDR on an
//     NVIDIA RTX card, else PushMPC's own inverse tone map (BT.2446 method A) in the filter.
//  7. Deband Auto (PushMPC's own pass on the source): on for 8-bit SDR sources with a low bitrate; never on 10-bit or
//     HDR; it may never cost a frame generation step.
//  8. The VSR style (RTX VSR model family) Auto: High bitrate wherever its files are there (least flicker, closest to
//     the original, measured), else Standard; never Streaming (halos).
//  9. The renderer's own work per shown frame counts against the same GPU budget (ShowCost): its HDR to SDR tone map
//     (an HDR source with Windows HDR off) and the desktop composition of a window (not fullscreen). HDR to SDR Auto puts
//     the tone map where it is cheaper for the plan: in PushMPC (once per source frame, before frame generation) or in the
//     renderer (once per shown frame); with frame generation that is PushMPC. On a fixed refresh, a multiplier that shows a
//     new frame on every refresh must fit with kFixedRefreshSpareMs to spare (a late frame there repeats a whole refresh;
//     VRR absorbs it), so windowed playback at the budget edge takes the next even cadence (240 Hz: 5x) instead.
// The costs start from the measured RTX 5090 tables (times a per-card factor) and are refined from pushcore's GPU
// timings and PushFlow's once-per-card speed test (Costs, HKCU\Software\PushMPC\Learned).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <format>
#include <string>
#include <utility>
#include <vector>
#include "caps.h"         // Gpu, Caps: what the GPU and the loaded core can do; the per-family / per-method table
#include "methods.h"      // the upscalers and the frame generation methods: rows, orders, tiers, names; the anime upscalers' pick (anime_sr.h)
#include "nr_cost.h"      // Neural Rendering's work sizes and cost
#include "plan_costs.h"   // Costs: this run's copy of the priors, what a measurement teaches it
#include "plan_types.h"   // Display, Source, Running, Choice, the budget and bitrate constants (and the settings)
#include "sizes.h"        // Pix, Even, the upscale targets

namespace pm {

// Anime round 5: Auto's animation mode until the user's verdict on the split-screen pairs (V1-V4: "Camera only" answers
// set it to 1). 0 Full, 1 Camera only, 2 Off. One value for every drawn picture: no class is remembered per show.
inline constexpr int kAnimModeAuto = 0;
// Flash / impact protection (HoldTransients) is OFF in Auto (the user's decision, 2026-12-03: interpolation always runs;
// before, 2026-11-26 to 12-03, it was on for every video). HoldTransients = On restores that behaviour exactly: flashes,
// impact and inserted frames held whole on every video (live action: the still-shot test) and Animation Off's flash test
// (heldFrames 3). The scene-cut guard is separate; with Flash protection Off it interpolates a brightness step inside the
// same shot (P55, VfgShotChange.hlsl rule 8), with it On it cuts there as before.
// Pop-in protection (HoldUnexplained, P55, the user's decision 2026-12-03 "separate switch, keep on"): on animation,
// objects no motion explains (smears, objects that appear) are shown as drawn. Its own switch, ON in Auto; before P55
// it rode on Flash protection, so turning that off (b3770df) had removed it.
// Line-art protection is OFF in Auto (P27, 2026-12-03): its per-pixel test compares each generated frame with the nearest
// real frame warped by the camera only, so a character moving against the camera had its in-between outlines replaced
// by flat colour (the Animation On "wet paint" garble; the user's blind pair picked it off). LineArt = On still turns it on.
inline constexpr bool kHoldTransientsAuto = false, kHoldLiveTransientsAuto = true, kLineArtAuto = false;
inline constexpr bool kHoldUnexplainedAuto = true;
// item 4: the sign hold (typeset signs, burned-in lines and credits standing over a pan) on animation
inline constexpr bool kSignsAuto = true;
// P305 (the user's decision 12-05): Auto's anime upscaler beside the driver's Video Super Resolution (above DVD size)
// can cost a frame generation step (1080p drawn on a 4K 240 Hz screen: 10x -> 9x by the cost estimate). The presets
// decide: Prefer visuals (the default) keeps the anime upscaler at the lower step, Prefer smoothness keeps the higher step
// with the driver's Video Super Resolution. withAnime: Auto's choice with the anime upscaler; withVsr: the same input
// without it. A pinned upscaler never comes here (pinned values win).
// Film-grain removal: Auto is off in both presets until it is proven never worse on clean film and Auto counts its cost (then
// Auto = pushcore 2: on while the meter has evidence); a pinned On / Off wins in both.
inline int GrainRemovalValue(const Settings& s, AutoPreset /*preset: both the same*/)
{
    return s.grainRemoval == kOff || s.grainRemoval == kAuto ? 0 : 1;
}
inline Choice AnimeSrOrFgStep(AutoPreset preset, Choice withAnime, Choice withVsr)
{
    if (withVsr.multiplier <= withAnime.multiplier) return withAnime;   // no frame generation step lost
    const size_t cut = withAnime.animeSrNote.find(L"; before the driver's");
    const std::wstring cand = withAnime.animeSrNote.substr(0, cut);
    if (preset == AutoPreset::Smoothness) {
        withVsr.animeSrNote = std::format(L"candidate {}; it would lower frame generation to {}x: Prefer smoothness keeps {}x with the driver's Video Super Resolution",
                                          cand, withAnime.multiplier, withVsr.multiplier);
        return withVsr;
    }
    withAnime.animeSrNote += std::format(L"; frame generation {}x instead of {}x: Prefer visuals keeps the anime upscaler", withAnime.multiplier, withVsr.multiplier);
    return withAnime;
}
inline constexpr double kEnlargeFrom = 1.05;   // a picture within 5 % of the output size is not enlarged
// the cut guard's hysteresis (P324): how far over the budget a running guard with optical flow may stay
constexpr double kGuardFlowHoldMs = 1.0;
struct FgPick { FgMethod m = FgMethod::Vfg; int mult = 1; int q = 1; std::wstring stop; };   // a frame generation plan; stop: why no more
// NRS7: one work size of NR and its cost. above: larger than the running one, costed with no FG tier hold and no margin waiver (the running
// graph's learned costs were measured at the smaller size)
struct NrSizeStep { int size; double ms; bool above; };
// What the stages of one plan hand to each other
struct PlanState {
    int level = 0;            // the upscaler's level: RTX VSR 1..4, 1 for the others, 0 off
    int visTier = 0;          // Prefer visuals' VFG quality: 0 High; 1 Medium (no RTX VSR level lets High reach 2x); 2 Low (none lets Medium either)
    double animeSrMs = 0;     // the chosen anime upscaler's cost a frame
    double debandMs = 0;      // the deband while it counts
    double holdMs = 0;        // the sign hold while it is on (per source frame)
    double linePerGenMs = 0;  // line-art protection while it is on: it composes on every generated frame
    double nrMs = 0;          // NR at the work size being planned
    bool nr = false, nrAboveRunning = false;   // NRS6: NR is in the plan the fit tests see; at a size above the running one (NrSizeStep.above)
    std::vector<NrSizeStep> nrSteps;   // NRS7: the sizes NR may take, largest first (empty = its size does not move)
    size_t nrStep = 0;        // the one taken
};
// the plan with the best upscaler this GPU has (or the user's)
inline Choice PlanWith(const Settings& s, const Source& src, const Display& d, const Costs& costsIn, const Gpu& g, const Running& run)
{
    Choice r; wire::Resolve(s, r.wire.v);   // the wire rows: the user's pinned words (policy values join here, B1)
    Costs c = costsIn;
    // the family's priors (logic/auto/caps.h kFamilies, where each is explained) until the running graph has measured them
    const FamilyFacts& fam = FactsOf(g.family);
    if (!c.learnedVsr) { c.vsrScale *= fam.vsr; c.fsrSr *= g.has(kCapHlxFsr4) ? fam.fsrSr * fam.hlxSr : fam.fsrSr; }
    for (int k : { int(kKeyDlssg), int(kKeyDlssgLite) }) if (!c.fgLearned[k]) c.fgScale[k] *= fam.dlssg;
    c.nvofTuring = fam.turing;
    const double fps = src.fps > 1 ? src.fps : 23.976;
    r.budgetMs = 1000.0 / fps * kBudgetShare;
    // --- animation: held drawings are re-timed by pushcore whenever frame generation runs (unless Off)
    if (s.animation == kOff) { r.animation = false; r.animNote = L"off (held drawings are not re-timed)"; }
    else if (s.animation != kAuto) { r.animation = true; r.animNote = L"on"; }
    else if (src.contentClass == 1 && src.contentCg) {
        r.animation = true; r.drawnCg = true;
        r.animNote = std::format(L"on, drawn animation measured in the picture ({:.0f} %), rendered 3D CG: held drawings re-timed, no sign hold, line art, anime deband or _DS upscaler", 100.0 * src.contentConf);
    }
    else if (src.contentClass == 1) { r.animation = true; r.animNote = std::format(L"on, hand-drawn animation measured in the picture ({:.0f} %)", 100.0 * src.contentConf); }
    else if (src.contentClass > 1) {
        static const wchar_t* kWhat[5] = { L"", L"", L"3D CG animation", L"live action", L"game footage" };
        r.animation = false; r.animNote = std::format(L"off, {} measured in the picture ({:.0f} %); held frames are still re-timed", kWhat[src.contentClass], 100.0 * src.contentConf);
    }
    // not decided yet: off (the safe side: line art, sign hold, the anime deband preset and upscaler stay off; held
    // frames are still re-timed by pushcore's own partial-hold gate). The whole-frame held share alone called 4K live
    // action "animation" on 62 % of its run time in the round-2 corpus, so it is no longer a decision input.
    else { r.animation = false; r.animNote = L"Auto, measuring (off until the picture is measured as drawn animation)"; }
    // what the drawn treatment includes (content_detect.h DrawnPolicy): the user's Animation On is hand-drawn's
    r.policy = !r.animation ? pushmpc::content::kPolicyNotDrawn : r.drawnCg ? pushmpc::content::kPolicyDrawnCg : pushmpc::content::kPolicyHandDrawn;
    // --- the animation mode (round 5): the setting, else the user's own choice for this show, else Auto's default
    {
        static const wchar_t* kModeName[3] = { L"Full", L"Camera only", L"Off" };
        if (s.animMode >= 0 && s.animMode <= 2) { r.animMode = s.animMode; r.animModeNote = std::wstring(kModeName[r.animMode]); }
        else if (src.showChoice >= 0 && src.showChoice <= 2) { r.animMode = src.showChoice; r.animModeNote = std::wstring(kModeName[r.animMode]) + L", this show's choice"; }
        else { r.animMode = kAnimModeAuto; r.animModeNote = std::wstring(kModeName[r.animMode]) + L" (Auto)"; }
        const bool trans = s.holdTransients == kOff ? false : s.holdTransients == kAuto ? kHoldTransientsAuto : true;
        const bool popin = s.holdUnexplained == kOff ? false : s.holdUnexplained == kAuto ? kHoldUnexplainedAuto : true;   // P55: on animation (the core also checks the drawn evidence per pair)
        const bool line = s.lineArt == kOff ? false : s.lineArt == kAuto ? (kLineArtAuto && r.animation && r.policy.lineArt) : true;
        const bool signs = kSignsAuto && r.animation && r.policy.signHold && s.lineArt != kOff;   // follows the line-art switch (no page control of its own)
        // the sign hold's text gate follows the measured class (content_detect.h SignGateFor), not the treatment asked for
        const bool strict = pushmpc::content::SignGateFor(src.contentClass, src.contentClass == 1 && src.contentCg) == pushmpc::content::SignGate::Strict;
        r.holdFlags = (trans ? 1u : 0u) | (line ? 2u : 0u) | (signs ? 4u : 0u) | (trans && (s.holdTransients != kAuto || kHoldLiveTransientsAuto) ? 8u : 0u) |
                      (signs && strict ? 32u : 0u) | (popin && r.animation ? 64u : 0u);
    }
    const bool lowBitrate = src.bppEq >= 0 && src.bppEq <= kLowBitrateBpp;
    const std::wstring rateNote = src.bppEq < 0 ? L"bitrate unknown" : std::format(L"{} bitrate ({:.2f} bits per pixel)", lowBitrate ? L"low" : L"high", src.bppEq);

    // the Intel self-tests' measurements are the priors (absolute: measured on this GPU)
    if (g.ivsrMs4k > 0 && !c.ivsrMeasured) { c.ivsrSr = g.ivsrMs4k; c.ivsrMeasured = true; }
    if (g.vplMs1080 > 0 && !c.vplMeasured) { c.vplFi = g.vplMs1080; c.vplMeasured = true; }
    if (g.xessMs4k > 0 && !c.xessMeasured) { c.xessSr = g.xessMs4k; c.xessMeasured = true; }
    if (g.xefgMs4k > 0 && !c.xefgMeasured) { c.xefgPerFrame = g.xefgMs4k; c.xefgMeasured = true; }
    // Intel's upscalers (Auto, no RTX VSR): XeSS SR (temporal AI on an Intel GPU's XMX engines) and Intel VSR (the driver's
    // video processor) are candidates against FSR / NIS by cost, in that order of expected quality: Auto takes the first
    // that costs no frame generation step against the shader upscaler and fits the budget (the same costs, measured where
    // known). XeSS SR also on the GPUs without a better upscaler (GTX, RX 5000 and older, other GPUs: DP4a), after its self-test.
    const bool xessAuto = g.has(kCapXessSr) && fam.xess;
    if (s.upscaler == Upscaler::Auto && !g.has(kCapRtxVsr) && (xessAuto || g.has(kCapIvsr))) {
        // no driver Video Super Resolution here (XeSS SR is a shader upscaler): Auto's anime upscaler comes first on
        // drawn animation, as on every GPU without one (content_detect.h AutoAnimeSrBesideVsr, every player)
        // P302 (the user's decision 12-05): with Intel VSR too above DVD size (AutoAnimeSrBesideVsr(true, src.h))
        const bool animeFirst = !g.has(kCapIvsr) || pushmpc::content::AutoAnimeSrBesideVsr(true, src.h);
        if (animeFirst && g.has(kCapAnimeSr)) {
            Gpu ga = g; ga.available &= ~((1u << kCapXessSr) | (1u << kCapIvsr));   // no recursion back into this branch
            Choice ca = PlanWith(s, src, d, costsIn, ga, run);   // costsIn: the inner plan applies the family factors itself
            if (ca.srMethod == Upscaler::Anime) {
                if (!g.has(kCapIvsr)) return ca;
                ca.animeSrNote += std::format(L"; before the driver's Video Super Resolution: drawn, above DVD size ({} lines)", src.h);
                Gpu gv = g; gv.available &= ~(1u << kCapAnimeSr);   // the same input with Intel VSR (P305: the presets decide)
                return AnimeSrOrFgStep(s.preset, std::move(ca), PlanWith(s, src, d, costsIn, gv, run));
            }
        }
        Settings sf = s; sf.upscaler = UpscalerThatRuns(g, Upscaler::Auto);
        Choice cf = PlanWith(sf, src, d, costsIn, g, run);
        std::wstring why;
        for (const Upscaler u : { Upscaler::Xess, Upscaler::IntelVsr }) {
            if (u == Upscaler::Xess ? !xessAuto : !g.has(kCapIvsr)) continue;
            const wchar_t* name = u == Upscaler::Xess ? L"XeSS SR" : L"Intel VSR";
            Settings si = s; si.upscaler = u;
            Choice ci = PlanWith(si, src, d, costsIn, g, run);
            if (!ci.sr) return cf;   // nothing to upscale: the same either way
            if (ci.multiplier >= cf.multiplier && (ci.predictedMs <= ci.budgetMs || ci.predictedMs <= cf.predictedMs)) {
                ci.sharperNote += std::format(L" ({}: no frame generation step lost){}", name, why);
                return ci;
            }
            why += std::format(L" ({} would cost frame generation: {}x instead of {}x, or {:.1f} of {:.1f} ms)", name, ci.multiplier, cf.multiplier, ci.predictedMs, ci.budgetMs);
        }
        cf.sharperNote += why;
        return cf;
    }
    // --- the upscaler: the user's choice when this GPU can run it, else the one that runs in its place, with the reason
    Upscaler method = UpscalerThatRuns(g, s.upscaler);
    const UpRow& picked = UpRowOf(s.upscaler);
    const std::wstring methodNote = s.upscaler == Upscaler::Auto || method == s.upscaler ? L"" : std::format(L" ({}: {})", picked.name, g.reason[picked.cap]);
    r.srMethod = method;
    bool rtxSr = method == Upscaler::Rtx;

    // --- output size: VSR to the target, or the source size (a source at or above the target: artifact reduction)
    const Extent target = TargetExtent(s.target, d.height);
    const double scale = std::min(double(target.w) / src.w, double(target.h) / src.h);
    const bool fillsScreen = s.target == UpscaleTarget::Screen && d.height < 1440 && std::min(double(d.width) / src.w, double(d.height) / src.h) <= kEnlargeFrom;
    const bool atOutput = scale <= kEnlargeFrom || (fillsScreen && s.sharper == kAuto);
    uint32_t upW = src.w, upH = src.h;
    if (!atOutput) { upW = Even(src.w * scale); upH = Even(src.h * scale); }

    // --- anime upscalers (anime_sr.h): animation only, and only when the picture is enlarged (they are 2x / 4x
    // models, no artifact reduction at the output size). Asked for (Upscaler Anime): the setting's model or Auto's; Auto:
    // the best fitting one where the driver's Video Super Resolution (RTX VSR, ZLUDA VSR, Intel VSR) is not available, and
    // before it once the verdict sets kAnimeSrBeforeDriverVsr (content_detect.h, every player); HDR by AutoAnimeSrTakesTransfer
    // (pushcore feeds the model its SDR-like proxy: allowed)
    PlanState p;
    r.animeModel = -1;
    // Upscaler Anime is a pin (pinned values win): it runs from the first frame on any content the GPU can enlarge,
    // without waiting for the drawn-animation verdict; Auto's own choice still waits for it
    const bool asked = s.upscaler == Upscaler::Anime;
    if (g.has(kCapAnimeSr) && (asked || (r.animation && r.policy.animeUpscaler)) && !atOutput && src.h <= kFullHdH) {
        const bool driverVsr = g.has(kCapRtxVsr) || g.has(kCapIvsr);   // the driver VSRs this Auto runs (RTX VSR, Intel VSR)
        const bool autoWants = s.upscaler == Upscaler::Auto && run.ladderUpCap < 1 && pushmpc::content::AutoAnimeSrBesideVsr(driverVsr, src.h) &&
                               pushmpc::content::AutoAnimeSrTakesTransfer(pushmpc::content::AnimeSrFeed::PushcoreProxy, src.hdr ? 16 : 1);
        // the _DS (denoise + sharpen) variants only where the policy allows them (hand-drawn): on rendered CG they are
        // further from the master than the default scaler (measured), so the plain model even at a low bitrate
        // pinned with no model inside the share (pinned values win): the lightest one, over the budget (the note says so)
        const AnimeSrPick pick = PickAnimeSrOrLightest(src.w, src.h, upW, upH, src.fps, lowBitrate && r.policy.animeUpscalerDs, c.card, c.animeSrLearned,
                                                       asked ? AnimeSrModelIndex(s.animeModel) : -1, asked);
        r.animeSrNote = asked ? L"pinned: " + pick.note : pick.note;
        if (!asked) r.animeSrSkipLearned = AnimeSrSkippedByLearned(pick, src.w, src.h, upW, upH, src.fps, lowBitrate && r.policy.animeUpscalerDs, c.card, c.animeSrLearned);
        if ((asked || autoWants) && pick.model >= 0) {
            method = Upscaler::Anime; r.animeModel = pick.model; p.animeSrMs = pick.ms;
            if (!asked && driverVsr) r.animeSrNote += std::format(L"; before the driver's Video Super Resolution: drawn, above DVD size ({} lines)", src.h);
        }
        else if (!asked && s.upscaler != Upscaler::Auto && pick.model >= 0)   // P324: the pin is the reason, not the size
            r.animeSrNote = L"candidate " + pick.note + L"; Upscaler pinned to " + UpscalerName(s.upscaler);
        else if (!asked && !autoWants && pick.model >= 0) r.animeSrNote = L"candidate " + pick.note + std::format(L"; the driver's Video Super Resolution stays first at DVD size and below ({} lines)", src.h);
        else if (!asked && autoWants && driverVsr) r.animeSrNote = L"none fits beside the rest (" + pick.note + L"); the driver's Video Super Resolution instead";
    } else if (asked) {
        r.animeSrNote = !g.has(kCapAnimeSr) ? L"pinned, not available" : src.h > kFullHdH ? L"pinned, not used: the source is above 1080 lines" : L"pinned, not used: the picture is not enlarged";
    }
    if (method == Upscaler::Anime && r.animeModel < 0) method = UpscalerThatRuns(g, Upscaler::Auto);
    r.srMethod = method;
    rtxSr = method == Upscaler::Rtx;

    // --- SDR to HDR (display mode first: it is part of the base cost)
    if (s.sdrToHdr == kOff) { r.hdr = false; r.hdrNote = L"off"; }
    else if (src.hdr) { r.hdr = false; r.hdrNote = L"off, the video is already HDR"; }
    else if (!d.hdr) { r.hdr = false; r.hdrNote = L"off, Windows HDR is off"; }
    else {
        r.hdr = true;
        // the method: PushMPC's curve on every GPU (the default); RTX Video HDR only when asked for and available
        r.hdrItm = !(s.hdrMethod == HdrMethod::Rtx && g.has(kCapRtxHdr));
        // the boost: Auto by the source (High for a clean source, Low at a low bitrate (kLowBitrateBpp))
        std::wstring why;
        if (s.hdrBoost != HdrBoost::Auto) r.hdrBoost = s.hdrBoost;
        else if (src.bppEq >= 0 && src.bppEq <= kLowBitrateBpp) { r.hdrBoost = HdrBoost::Low; why = std::format(L", low bitrate ({:.2f} bits per pixel)", src.bppEq); }
        else if (src.tenBit || src.bppEq > kDebandBpp8Bit) { r.hdrBoost = HdrBoost::High; why = src.tenBit ? L", 10-bit source" : std::format(L", high bitrate ({:.2f} bits per pixel)", src.bppEq); }
        else { r.hdrBoost = HdrBoost::Medium; why = src.bppEq < 0 ? L", bitrate unknown" : std::format(L", {:.2f} bits per pixel", src.bppEq); }
        r.rtxHdrPeak = r.hdrBoost == HdrBoost::Low ? kRtxHdrPeakLow : r.hdrBoost == HdrBoost::Medium ? kRtxHdrPeakMedium : kRtxHdrPeakHigh;
        const std::wstring boost = r.hdrBoost == HdrBoost::Off ? L"boost off (SDR at 203 cd/m2)" : std::wstring(L"boost ") + HdrBoostStr(r.hdrBoost) + (s.hdrBoost == HdrBoost::Auto ? why : L"");
        std::wstring method = r.hdrItm ? L"PushMPC's curve" : std::format(L"RTX Video HDR, peak {} cd/m2", r.rtxHdrPeak);
        if (r.hdrItm && s.hdrMethod == HdrMethod::Rtx) method += L"; RTX Video HDR: " + g.reason[kCapRtxHdr];
        if (!r.hdrItm && r.hdrBoost == HdrBoost::Off) method = L"PushMPC's curve (boost off)";
        if (r.hdrBoost == HdrBoost::Off) r.hdrItm = true;   // Off: the direct mapping, the same on every GPU
        r.hdrLimit = s.hdrLimit && r.hdrBoost != HdrBoost::Off;
        r.hdrNote = std::wstring(s.sdrToHdr == kAuto ? L"on, Windows HDR is on" : L"on") + L" (" + method + L", " + boost
                  + (r.hdrBoost == HdrBoost::Off ? L"" : r.hdrLimit ? L", bright scenes limited" : L", no bright-scene limit") + L")";
    }

    // --- sharpening: fixed level, Off, or Auto (starts at level 1; artifact reduction only on a low bitrate, RTX only)
    bool srOn = false;
    if (s.sharper == kOff) { srOn = false; }
    else if (s.sharper != kAuto) { srOn = !(atOutput && !rtxSr); p.level = srOn ? s.sharper : 0; }
    else if (!atOutput) { srOn = true; p.level = 1; }
    else { srOn = false; } // decided after frame generation
    if (!rtxSr && srOn) p.level = 1;   // FSR / NIS have no levels
    // the Auto preset: Prefer visuals gives RTX VSR its top level BEFORE frame generation is planned; Prefer smoothness
    // gives it what frame generation leaves (the ladder below). VSR costs little next to frame generation (cost table,
    // 1080p to 4K: level 4 about 2.4 ms standard / 4.4 ms high bitrate; VFG High 4x about 26 ms)
    const bool vsrFirst = s.preset == AutoPreset::Visuals &&s.sharper == kAuto && rtxSr && srOn && !atOutput;
    if (vsrFirst) p.level = 4;
    const double pixOut = Pix(atOutput ? src.w : (s.sharper == kOff ? src.w : upW), atOutput ? src.h : (s.sharper == kOff ? src.h : upH));
    const double pixFg = s.sharper == kOff || atOutput ? Pix(src.w, src.h) : Pix(upW, upH);
    const bool upscaled = srOn && !atOutput;   // W4f: NR's work size below (NR runs on the SR output)

    // --- HDR to SDR (an HDR source with Windows HDR off): who tone-maps, and the renderer's work per shown frame
    const bool hdrToSdr = src.hdr && !d.hdr;
    const double pixSrc = Pix(src.w, src.h);
    auto coreTmAt = [&](int m) {
        return hdrToSdr && (s.hdrToSdr == HdrToSdr::PushMpc || (s.hdrToSdr == HdrToSdr::Auto && CoreToneMapCheaper(c, m, pixFg, pixSrc)));
    };
    auto show = [&](int m) { return ShowCost(c, d, hdrToSdr, coreTmAt(m), m, pixFg, pixSrc); };

    // --- VSR style: the user's, or Auto by the bitrate (streaming needs RTX 30+; both VFX families need their files)
    int family = int(VsrStyle::Standard);
    std::wstring styleNote;
    if (rtxSr && !atOutput) {
        VsrStyle st = s.vsrStyle;
        if (st == VsrStyle::Auto) {
            // the high bitrate style wherever its files are there, at every bitrate; never the streaming style. MEASURED
            // (RTX 5090, 2026-12-02, real excerpts against their originals, in motion): the standard style at level 4
            // flickers on still areas (held anime 0.81 RMS codes from frame to frame against 0.09 for a plain resize; high
            // bitrate level 4: 0.23) and the streaming style rings (halos ~3.7x a plain resize's); high bitrate was closer
            // to the original than the standard style on 37 of 45 inputs, the compressed web-stream ones included
            if (g.has(kCapVsrFamilies)) { st = VsrStyle::HighBitrate; styleNote = L", high bitrate style"; }
            else st = VsrStyle::Standard;
        } else if (st != VsrStyle::Standard && !g.has(kCapVsrFamilies)) {
            styleNote = L", standard style (" + g.reason[kCapVsrFamilies] + L")"; st = VsrStyle::Standard;
        } else if (st != VsrStyle::Standard) styleNote = std::format(L", {} style", VsrStyleLabel(st));
        family = int(st);
    }
    r.srFamily = family;

    // --- deband (PushMPC's pass on the source; 8-bit SDR only)
    const bool debandEligible = !src.hdr && !src.tenBit;
    const bool debandRate = src.bppEq >= 0 && (lowBitrate || src.bppEq <= kDebandBpp8Bit);
    bool deband = false;
    if (s.deband == kOff) r.debandNote = L"off";
    else if (!debandEligible) r.debandNote = src.hdr ? L"off, HDR source (banding is rare there)" : L"off, 10-bit source (banding is rare there)";
    else if (s.deband != kAuto) { deband = true; r.debandNote = L"on"; }
    else if (r.animation && kDebandAnimationAuto && r.policy.animeDeband) {
        // anime round 5: flat cel fills band in any 8-bit encode, so animation gets the pass whatever the bitrate, with
        // the anime preset (wider radius, less grain; grain seeded per drawing in pushcore); Blu-ray class keeps Low
        deband = true;
        r.debandNote = src.bppEq >= kDebandAnimeLowBpp ? std::format(L"on, animation (flat fills band), Low at {:.2f} bits per pixel", src.bppEq) : L"on, animation (flat fills band): anime preset";
    }
    else if (debandRate) { deband = true; r.debandNote = std::format(L"on, 8-bit source at {:.2f} bits per pixel", src.bppEq); }
    else r.debandNote = L"off, " + rateNote;
    r.debandStrength = int(s.debandStrength);
    if (deband && s.deband == kAuto && r.animation && kDebandAnimationAuto && r.policy.animeDeband) r.debandStrength = int(src.bppEq >= kDebandAnimeLowBpp ? DebandStrength::Low : DebandStrength::Anime);
    p.debandMs = deband ? DebandCost(c, r.debandStrength, src.w, src.h) : 0.0;

    // NR cost by family until measured (heavy on RTX 30 and on the RX 7000 worker)
    // (W4c: a learned cost replaces it below, NrPlanMs, at the plan's NR work size and temporal flag)
    auto nrPriorOf = [&](double nrMs) { return fam.nrMs > 0 ? fam.nrMs : nrMs * fam.nr; };
    p.nrMs = nrPriorOf(c.nrMs);
    auto lineMs = [&](int mm) { return p.linePerGenMs * std::max(0, mm - 1); };
    // the armed held-frame route's measured work (only with frame generation: the route runs only there): its own term in
    // every plan with frame generation (round 10, the user's "Count the cost": the highest multiplier that fits once drawn
    // animation is re-timed; RouteWatch says when it is counted). Never in fgScale / base4k / the learned costs.
    const double routeMs = RouteMeanMs(src.route);
    auto routeNote = [&]() { return routeMs > 0 ? std::format(L", {:.1f} ms of it the held-frame route", routeMs) : std::wstring(); };
    auto baseCost = [&](bool nr) {
        return c.base4k * pixFg * c.card + p.debandMs + p.holdMs + (nr ? p.nrMs : 0) + (r.hdr ? (r.hdrItm ? c.itm4k : c.hdr4k * c.card) * pixFg : 0);
    };
    auto vsr = [&](int l) { return srOn ? VsrCost(c, l, atOutput, pixOut, family, method, p.animeSrMs) : 0.0; };

    // --- frame generation: method, multiplier (base quality), then the quality upgrade
    // P597 (B): the FG cost the tier / multiplier choice counts (rung 2's per-pair cost for the running tier, Rung2Carries)
    auto fgChoiceCost = [&](FgMethod m, int q, int mm) { return FgCost(c, m, Rung2Carries(run, m, q, mm) ? q - 1 : q, mm, pixFg); };
    // NRS6: the margin for FG beside NR (kNrFgMargin4kMs), waived for the running tier (the deband / sign-hold checks plan without NR)
    auto nrFgMargin = [&](FgMethod m, int q, int mm) { return p.nr && mm >= 2 && (p.nrAboveRunning || !IsRunningTier(run, m, q, mm)) ? kNrFgMargin4kMs * pixFg : 0.0; };
    auto tierHoldFor = [&](FgMethod m, int q, int mm) { return p.nrAboveRunning ? 0.0 : TierHoldMs(run, m, q, mm); };
    auto costAt = [&](FgMethod m, int q, int mm, double base) { return base + vsr(p.level) + fgChoiceCost(m, q, mm) + c.guardScore * c.card + show(mm) + lineMs(mm) + routeMs; };   // the plan at mm (pickFor, fitsAt)
    const int liveCap = d.battery && s.onBattery == BatteryMode::Light ? 2 : s.autoCap;   // CAD-4e: Auto's caps as ONE value (delivery cap, battery Light 2x) for part B's live max: pass 0 and the outcome gate
    // CAD-7: part B's built multiplier at mm x fps (pass 0 and the outcome gate): u = the whole count for every seen cadence (0 = none); the live cap
    // (LiveMax) binds only where k must change live (u above mm); one seen cadence = fps (u = mm) is never capped, so it asks what none asks
    auto builtAt = [&](FgMethod m, int mm) { const int u = BuiltMult(fps * mm, src.cad, src.nCad, g.core.Max()); return u > mm && u > LiveMax(m, g, r.sr && r.srMethod == Upscaler::IntelVsr, liveCap) ? 0 : u; };
    auto pickFor = [&](FgMethod m, int q, double base, std::wstring& stop) {
        // "Highest that fits": among the multipliers that fit the display and the budget, the best on this screen (cadence.h
        // BestOnScreen). So an even multiplier wins whenever it is as smooth (5x over 6x-8x at 240 Hz), but Auto never drops to a
        // much lower one just for evenness (High at 240 Hz: 4x, uneven, holds 12.5 ms; 2x, even, would hold 20.8 ms).
        int lastFit = 1, skipped = 0; BestOnScreen on;
        std::wstring brk;
        const int maxM = s.autoCap >= 2 ? std::min(MaxMultiplier(m, g), s.autoCap) : MaxMultiplier(m, g);
        int pass = src.nCad ? 0 : 1;   // CAD-3b6: pass 0 keeps only a whole count for every seen cadence (part B); none kept but some skipped: pass 1 = part A (today's loop)
        for (;; ++pass, lastFit = 1, on = {}, brk.clear()) {
        for (int mm = 2; mm <= maxM; ++mm) {
            const double out = fps * mm;
            if (out > d.refreshHz * kRefreshSlack) { brk = std::format(L"refresh {:.2f} Hz ({}x would be {:.1f} fps)", d.refreshHz, mm, out); break; }
            // the plan at mm: frame generation, the cut guard's test (always with frame generation), the renderer's work
            // for mm shown frames; one new frame per refresh on a fixed refresh needs kFixedRefreshSpareMs more
            const double cost = costAt(m, q, mm, base);
            const double spare = EveryRefresh(d.refreshHz, d.vrr, out) ? kFixedRefreshSpareMs : 0.0;
            const double tierHold = tierHoldFor(m, q, mm);   // P583: the running tier keeps its multiplier within kTierHoldMs
            if (cost > r.budgetMs + tierHold) { brk = std::format(L"GPU budget ({} {}x would take {:.1f} of {:.1f} ms{})", FgMethodLabel(m, g), mm, cost, r.budgetMs, routeNote()); break; }
            if (cost + spare > r.budgetMs + tierHold) {
                brk = std::format(L"GPU budget ({} {}x would take {:.1f} of {:.1f} ms{}; a new frame on every refresh of a fixed {:.2f} Hz needs {:.0f} ms spare)",
                                  FgMethodLabel(m, g), mm, cost, r.budgetMs, routeNote(), d.refreshHz, spare);
                break;
            }
            if (const double margin = nrFgMargin(m, q, mm); margin > 0 && cost + spare + margin > r.budgetMs + tierHold) {
                brk = std::format(L"GPU budget ({} {}x would take {:.1f} of {:.1f} ms{}; frame generation beside NR needs {:.1f} ms spare)",
                                  FgMethodLabel(m, g), mm, cost, r.budgetMs, routeNote(), margin);
                break;
            }
            if (!pass && !builtAt(m, mm) && ++skipped) continue;
            lastFit = mm; on.Offer(mm, d.refreshHz, d.vrr, fps);
        }
        if (pass || on.k >= 2 || !skipped) break; }
        int best = std::max(1, on.k);
        if (brk.empty()) brk = maxM < MaxMultiplier(m, g) ? std::format(L"{}x: Auto's cap after late frames in this file (delivery check or FG ladder hold)", maxM)
                                                        : std::format(L"{}x, the most {} makes", maxM, FgMethodLabel(m, g));
        if (best >= 2 && !on.even) brk = std::format(L"{}x is uneven at {:.2f} Hz but holds shortest ({:.1f} ms); next: {}", best, d.refreshHz, on.holdMs, brk);
        else if (lastFit > best) brk = std::format(L"cadence at {:.2f} Hz ({}x would not show frames shorter); next: {}", d.refreshHz, lastFit, brk);
        if (const int fl = std::min(run.ladderFloor, maxM); fl > best) { brk = std::format(L"{}x: the FG ladder's half holds it (multiplier floor, per-frame cost first); {}", fl, brk); best = fl; }   // CAD-23
        stop = pass && src.nCad ? L"part A, no whole count for every seen cadence; " + brk : brk;
        return best;
    };
    // the fit test pickFor uses, for one (method, quality, multiplier): the plan within the budget, plus the fixed-refresh spare
    auto fitsAt = [&](FgMethod m, int q, int mm, double base) { return costAt(m, q, mm, base) + (EveryRefresh(d.refreshHz, d.vrr, fps * mm) ? kFixedRefreshSpareMs : 0.0) + nrFgMargin(m, q, mm) <= r.budgetMs + tierHoldFor(m, q, mm); };   // P583 tier hold; NRS6 margin
    // only: try just this method (P837: the RX 9000 FSR 4 FG check below); FgMethod::Auto = the family order
    auto chooseFgIn = [&](double base, FgMethod only) {
        FgPick k;
        if (s.smoother == kOff) { k.mult = 1; k.stop = L"off"; return k; }
        std::vector<FgMethod> order = only != FgMethod::Auto ? std::vector<FgMethod>{ only } : FgOrder(g, c);
        std::wstring notes;
        // animation: DLSS-G after PushFlow. On a big jump between two drawings (a fast pan on twos, RTX 5090, 2026-11-26)
        // DLSS-G with FidelityFX flow doubled and smeared the line art, while VFG and PushFlow kept the lines whole; VFG
        // stays first (as clean as PushFlow there, and up to the engine's full multiplier for the re-timed spans)
        if (r.animation) {
            const auto dl = std::find(order.begin(), order.end(), FgMethod::Dlssg), pf = std::find(order.begin(), order.end(), FgMethod::PushFlow);
            if (dl != order.end() && pf != order.end() && dl < pf) { order.erase(dl); order.insert(std::find(order.begin(), order.end(), FgMethod::PushFlow) + 1, FgMethod::Dlssg); }
        }
        if (IsWeakGpu(g.family, g.name) && !c.pfBenched && s.fgMethod == FgMethod::Auto) notes = L"cold start: FSR FG first until PushFlow's speed test has measured this GPU; ";
        if (s.fgMethod != FgMethod::Auto) {
            if (g.has(CapOf(s.fgMethod))) order.insert(order.begin(), s.fgMethod);
            else notes = std::format(L"{} not available ({}); ", FgMethodLabel(s.fgMethod, g), g.reason[CapOf(s.fgMethod)]);
        }
        for (size_t i = 0; i < order.size(); ++i) {
            const FgMethod m = order[i];
            if (i > 0 && m == order[0] && s.fgMethod != FgMethod::Auto) continue;
            if (!g.has(CapOf(m))) { notes += std::format(L"{} not available ({}); ", FgMethodLabel(m, g), g.reason[CapOf(m)]); continue; }
            const Tiers t = TiersOf(m, s.fgQuality, g);
            std::wstring stop;
            int q = t.base;
            int mult = s.smoother != kAuto ? std::min(s.smoother, MaxMultiplier(m, g)) : pickFor(m, q, base, stop);
            // Prefer visuals: the method's top quality at the highest multiplier that fits. VFG runs at High (the user,
            // 2026-12-02: "Prefer Visuals goes for VFG at high"); where High cannot reach 2x here, Decide lowers RTX VSR's
            // level below until it does. Other methods (PushFlow Quality): the top quality where it reaches 2x, else their
            // base quality
            bool vfgVisuals = false;
            if (s.preset == AutoPreset::Visuals && m == FgMethod::Vfg && s.fgQuality == FgQuality::Auto) {
                // a card too weak for VFG High at 2x at any RTX VSR level: VFG Medium, else VFG Low (Decide sets the tier)
                vfgVisuals = true; q = p.visTier == 2 ? t.fallback : p.visTier == 1 ? t.base : t.upgrade;
                if (s.smoother == kAuto) { stop.clear(); mult = pickFor(m, q, base, stop); }
                // a pinned multiplier stays ("pinned values win"); the quality is Auto's: the highest that fits there, else Low
                else if (s.smoother != kOff && p.visTier == 0) {
                    q = t.fallback;
                    for (const int cand : {t.upgrade, t.base}) if (cand >= 0 && fitsAt(m, cand, mult, base)) { q = cand; break; }
                }
            } else if (s.smoother == kAuto && s.preset == AutoPreset::Visuals && t.upgrade >= 0) {
                std::wstring s2; const int m2 = pickFor(m, t.upgrade, base, s2);
                if (m2 >= 2) { mult = m2; q = t.upgrade; stop = s2; }
            }
            // Prefer smoothness: the lowest quality (VFG Low, PushFlow Fast) where it reaches a higher multiplier
            if (s.smoother == kAuto && s.preset == AutoPreset::Smoothness &&t.fallback >= 0 && t.fallback != kDlssgLiteQ && mult >= 2) {
                std::wstring s2; const int m2 = pickFor(m, t.fallback, base, s2);
                if (m2 > mult) { mult = m2; q = t.fallback; stop = s2; }
            }
            // Prefer smoothness with a pinned multiplier: the base quality where it fits there, else the lowest (the multiplier stays)
            if (s.smoother >= 2 && s.preset == AutoPreset::Smoothness && s.fgQuality == FgQuality::Auto && t.fallback >= 0 && t.fallback != kDlssgLiteQ && !fitsAt(m, q, mult, base)) q = t.fallback;
            if (vfgVisuals) {}   // Prefer visuals' VFG tiers are decided above
            else if (s.smoother == kAuto && mult < 2 && t.fallback >= 0) { std::wstring s2; const int m2 = pickFor(m, t.fallback, base, s2); if (m2 >= 2) { mult = m2; q = t.fallback; stop = s2; } }
            // DLSS-G FG Lite: taken when it reaches a higher multiplier than standard DLSS-G (a card where standard does not fit)
            else if (s.smoother == kAuto && m == FgMethod::Dlssg && t.fallback == kDlssgLiteQ) {
                std::wstring s2; const int m2 = pickFor(m, kDlssgLiteQ, base, s2);
                if (m2 > mult) { mult = m2; q = kDlssgLiteQ; stop = s2; }
            }
            if (mult >= 2) {
                k.m = m; k.mult = mult; k.q = q; k.stop = stop.empty() ? L"fixed" : stop;
                if (!notes.empty()) k.stop = notes + k.stop;
                return k;
            }
            notes += std::format(L"{} cannot reach 2x ({}); ", FgMethodLabel(m, g), stop);
            if (s.fgMethod != FgMethod::Auto && m == s.fgMethod) break;   // a forced method: no other
        }
        k.mult = 1; k.stop = notes.empty() ? L"no frame generation method on this GPU" : notes;
        return k;
    };
    // P837 (item 4, pick b): on an RX 9000 with FSR 4 FG, Auto (method and multiplier Auto) takes FSR 4 FG at 2x whenever it
    // reaches 2x within the budget, unless a method earlier in the order reaches a HIGHER multiplier (PushFlow 3x+ at 240 Hz
    // stays). The order itself is unchanged (DirectML VFG keeps its rung); a pinned multiplier or method never comes here.
    // P841 (orchestrator): a VFG pick (DirectML VFG / VFG-EMA) is exempt and stays: the frontier audit ranked FSR 4 FG above
    // PushFlow / HelixFG, not above our VFG model; between FSR 4 FG and VFG the fidelity re-measure decides later
    auto chooseFg = [&](double base) {
        FgPick k = chooseFgIn(base, FgMethod::Auto);
        if (g.family != kRdna4 || !g.has(kCapFsr4Fg) || s.fgMethod != FgMethod::Auto || s.smoother != kAuto) return k;
        if (k.m == FgMethod::Fsr || k.mult > 2 || (k.m == FgMethod::Vfg && k.mult >= 2)) return k;
        FgPick f = chooseFgIn(base, FgMethod::Fsr);
        if (f.m != FgMethod::Fsr || f.mult < 2) return k;
        f.mult = 2;
        f.stop = k.mult >= 2 ? std::format(L"FSR 4 FG first on RX 9000 ({} reaches 2x too, no higher); {}", FgMethodLabel(k.m, g), f.stop)
                             : std::format(L"FSR 4 FG first on RX 9000; {}", f.stop);
        return f;
    };

    // the ONE frame generation plan (rules 1-3 and Prefer visuals' VFG step-down): the final method, multiplier and quality
    // for a cost base, and RTX VSR's level for it (from its entry value on every call). Every admission test (deband,
    // line art and sign hold below) compares this final outcome, so no preset path can cost a frame generation step behind a guard's back
    const int level0 = p.level;
    auto planAt = [&](double base) {
        p.level = level0;
        FgPick fg = chooseFg(base);
        // Prefer visuals goes for VFG at High (the user, 2026-12-02): where VFG High cannot reach 2x next to RTX VSR level 4,
        // VSR comes down one level at a time until it does (VSR stays as high as VFG High allows). Where no level lets VFG
        // High reach 2x (a weak card): VFG Medium the same way from level 4 down, else VFG Low the same way, each at the full
        // multiplier it reaches at its level (the user, 2026-12-02: "Fall back to Medium", "Yes, step down", "Yes, allow
        // Low"; "dropping VFG's quality level hurts more than the upscaler's quality level"); where no VFG quality reaches 2x
        // at any level, the next method at its top quality next to level 4
        const bool vfgAuto = g.has(kCapVfg) && (s.fgMethod == FgMethod::Auto || s.fgMethod == FgMethod::Vfg) && s.fgQuality == FgQuality::Auto;
        // a pinned multiplier: RTX VSR level 4 first; where even VFG Low does not fit there, VSR comes down a level at a time
        if (vsrFirst && s.preset == AutoPreset::Visuals && vfgAuto && s.smoother >= 2 && fg.m == FgMethod::Vfg && fg.mult >= 2)
            while (p.level > 1 && !fitsAt(FgMethod::Vfg, fg.q, fg.mult, base)) { --p.level; fg = chooseFg(base); }
        // P832: on RTX 20 DLSS-G comes before DirectML VFG in the order: a DLSS-G pick at 2x+ stays (RTX VSR is not lowered for VFG)
        const bool dlssgAheadOfVfg = g.family == kRtx20 && fg.m == FgMethod::Dlssg && fg.mult >= 2;
        if (vsrFirst && s.preset == AutoPreset::Visuals && vfgAuto && s.smoother != kOff && !dlssgAheadOfVfg && !(fg.m == FgMethod::Vfg && fg.mult >= 2)) {
            auto vfg2 = [&] { return fg.m == FgMethod::Vfg && fg.mult >= 2; };
            const FgPick fg4 = fg;
            // the notes name the VFG qualities the loop below tried (visTier 0 / 1 / 2 = TiersOf's upgrade / base / fallback),
            // each once: "VFG High, Medium and Low"; DirectML VFG runs 1..2 only (P657, tiers 2 / 1 / 1), so there "VFG High and Medium"
            const Tiers vt = TiersOf(FgMethod::Vfg, FgQuality::Auto, g);
            constexpr int kVfgTiers = 3;
            auto tried = [&](int n) {
                const int qs[kVfgTiers] = { vt.upgrade, vt.base, vt.fallback };
                std::vector<std::wstring> v;
                for (int i = 0; i < n; ++i) { std::wstring q = QualityName(FgMethod::Vfg, qs[i]); if (std::find(v.begin(), v.end(), q) == v.end()) v.push_back(q); }
                std::wstring o = L"VFG";
                for (size_t i = 0; i < v.size(); ++i) o += (i == 0 ? L" " : i + 1 == v.size() ? L" and " : L", ") + v[i];
                return o;
            };
            while (p.level > 1 && !vfg2()) { --p.level; fg = chooseFg(base); }
            for (int tier = 1; tier <= 2 && !vfg2(); ++tier) {
                p.visTier = tier; p.level = 4; fg = chooseFg(base);
                while (p.level > 1 && !vfg2()) { --p.level; fg = chooseFg(base); }
            }
            if (p.visTier > 0 && vfg2())
                fg.stop = std::format(L"{} cannot reach 2x; VFG {} {}x at RTX VSR level {}; {}", tried(p.visTier),
                                      QualityName(fg.m, fg.q), fg.mult, p.level, fg.stop);
            else if (!vfg2()) { p.level = 4; fg = fg4; fg.stop = tried(kVfgTiers) + L" cannot reach 2x at any RTX VSR level; " + fg.stop; }
            p.visTier = 0;
        }
        // no frame generation next to RTX VSR's top level (Prefer visuals): RTX VSR takes the highest level whose
        // plan fits the budget (the fill below raises it from level 1); level 4 alone may not fit on a weak card
        if (vsrFirst && fg.mult < 2) p.level = 1;
        return fg;
    };
    // NRS7 (the user, 12-07): NR priority Performance's work size is the rung after RTX VSR's level and before frame generation's
    // quality and multiplier (LAD1 order): the largest step whose final plan keeps the smallest step's FG method and quality at
    // its multiplier or more (when that is 2x or more). The search costs a step above the running size with kNrSizeUpSpareMs
    // more; the chosen step plans at its own cost
    auto planFg = [&](bool withNr) {
        p.nr = withNr; p.nrStep = 0;
        auto at = [&](size_t i, bool search) {
            if (withNr && i < p.nrSteps.size()) { p.nrAboveRunning = search && p.nrSteps[i].above; p.nrMs = p.nrSteps[i].ms + (p.nrAboveRunning ? kNrSizeUpSpareMs : 0.0); }
            return planAt(baseCost(withNr));
        };
        if (withNr && p.nrSteps.size() > 1)
            if (const FgPick w = at(p.nrSteps.size() - 1, true); w.mult >= 2)
                for (FgPick k; p.nrStep + 1 < p.nrSteps.size(); ++p.nrStep)
                    if (k = at(p.nrStep, true); k.mult >= w.mult && k.m == w.m && k.q == w.q) break;
        return at(p.nrStep, false);
    };

    // Auto's deband gives way to the holds below (line art, sign hold), to Neural Rendering and to frame generation: its cost counts after all three
    const bool debandAuto = deband && s.deband == kAuto;
    const double debandAutoMs = debandAuto ? std::exchange(p.debandMs, 0.0) : 0.0;
    // film-grain removal: both presets the same, a pinned value wins
    r.grainRemoval = GrainRemovalValue(s, s.preset);
    r.grainStrength = s.grainStrength;
    r.grainNote = s.grainRemoval == kOff ? L"off" : s.grainRemoval != kAuto ? L"on (pinned)" : L"Auto: off until its checks on clean film are done";

    // line-art protection and the sign hold stay on; the multiplier drops to the highest that fits with them (round 11, the
    // user's "Allow the multiplier to drop", 2026-11-30; before it they gave way to a frame generation step). They go
    // only where keeping them would leave no frame generation at all: they act on generated frames only. pushcore still
    // drops them at run time when the measured p95 has no room (its safety net, not the plan)
    constexpr uint32_t kLineOrSigns = PUSHCORE_HOLD_LINE_ART | PUSHCORE_HOLD_SIGNS;
    if (r.holdFlags & kLineOrSigns) {
        const int without = planFg(false).mult;
        // round 12b: no line-art prior when the counted route term measured the line-art compose (it runs inside the
        // hold compose: RouteCost.lineInCompose); the prior stays for a plan without that measurement
        p.linePerGenMs = (r.holdFlags & 2u) && !RouteCountsLineArt(src.route) ? kLineArtMs4k * pixFg * c.card : 0.0;
        // the sign hold: its measured cost once learned (round 12b, LearnRest; kept out of base4k), else the prior
        p.holdMs = (r.holdFlags & 4u) ? c.signs4k * pixFg * c.card : 0.0;
        const int with = planFg(false).mult;
        const wchar_t* what = (r.holdFlags & kLineOrSigns) == kLineOrSigns ? L"line art and sign hold" : (r.holdFlags & 2u) ? L"line art" : L"sign hold";
        if (with < 2 && without >= 2) { r.holdFlags &= ~kLineOrSigns; p.holdMs = 0; p.linePerGenMs = 0; r.animModeNote += std::format(L"; {} off (with them no frame generation would fit)", what); }
        else if (with < without) r.animModeNote += std::format(L"; {} kept at {}x ({}x without them)", what, with, without);
    }

    // --- Neural Rendering (DLSS 5 NR, the AMD ports): only when the user turns it on (and this GPU has an NR runtime).
    // The general Auto never turns it on: it changes the look of the picture and is very heavy; a legacy Auto (kAuto) is
    // Off. Neural Rendering's own drop-down: Custom (kNrCustom) runs it with its own look. Its own Auto (kNrAuto) runs the
    // user's preset (NrAutoPick: the measured content class only, never the Animation setting or file names); pushcore gets
    // the preset's dials (r.nrAuto / r.nrDials -> PushMpcNrWire.h NrFillCore, autopick.h ToCore)
    bool nr = false;
    r.nrCoreDials = g.nrDials;
    if (s.cleanUp == kNrAuto) {
        if (!g.has(kCapNr)) r.cleanNote = L"off, " + g.reason[kCapNr];
        else {
            NrAutoChoice a = NrAutoPick(s.nrPreset, src.contentClass, src.contentCg);
            // W3c: a measured hand-drawn switch-off is held until the next scene cut (src.nrCut, NrCutHold), then stays off
            if (src.nrCut == 1 && !a.on) { a.on = true; a.why = L"hand-drawn animation measured: off at the next scene cut"; }
            else if (src.nrCut == 2) { a.on = false; a.why = L"hand-drawn animation, switched off at a scene cut (until a settings change or the next file)"; }
            nr = a.on; r.nrAuto = a.on; r.nrDials = a.d;
            // W3d: an older core cannot take the preset's dials: it runs the engine's default look (NrFillCore), said plainly
            r.cleanNote = !a.on ? std::format(L"off, {}: {}", NrPresetStr(s.nrPreset), a.why)
                        : g.nrDials ? std::format(L"on, {} ({})", NrPresetStr(s.nrPreset), a.why)
                        : std::format(L"on, engine default look (this engine cannot take preset settings; {})", a.why);
        }
    }
    else if (s.cleanUp != kNrCustom) { r.cleanNote = L"off"; }
    else if (!g.has(kCapNr)) { r.cleanNote = L"off, " + g.reason[kCapNr]; }
    else { nr = true; r.cleanNote = L"on"; }
    // battery Light runs without NR (its block below), so the FG plan never counts it (B2M finding 1)
    if (nr && d.battery && s.onBattery == BatteryMode::Light) { nr = false; r.nrAuto = false; r.cleanNote = L"off (on battery)"; }
    r.nr = nr;
    // W4a (orchestrator's call, no new local measurement): the prior is the 1080p work size. Until this PC has measured NR
    // (learnedNr), an Auto preset that runs at its own size on a core that takes the dials counts the prior scaled up with the
    // NR work size (W4f: NrSizeScale, 3x at 4K; W4a's was the pixel ratio), never below the prior: so the first plan does not
    // over-commit frame generation and step down later. Custom and an older core's default look keep the prior (their conditions match it). Temporal is not modelled.
    // W4c: the NR work size and temporal flag this plan runs (an Auto preset on a dials core: its size / temporal; Custom and an
    // older core: the engine default, Realtime, temporal off). A learned cost (any size / flag, NrPlanMs) replaces the prior; with
    // none, the prior x NrSizeScale (W4f: 3x at 4K, was W4a's pixel ratio 4x), never below it (Realtime never exceeds 1080p:
    // x1 as before). W4f: NR works on the SR output (SR -> NR), so the work size comes from the enlarged size when this plan
    // enlarges (upscaled: srOn && !atOutput, fixed before frame generation), else from the source.
    const bool nrDialsRun = nr && r.nrAuto && r.nrCoreDials;
    auto nrWorkMpxAt = [&](int size) { return NrWorkMpx(upscaled ? upW : src.w, upscaled ? upH : src.h, size); };
    const double nrWorkMpx = nrWorkMpxAt(nrDialsRun ? r.nrDials.size : kNrSizeRealtime);
    // NRS5 (interim, decision memo NRS1 section 4): a learned cost never plans below the prior x the size scale. The learned NR
    // (the NR stage's own timing) under-read the graph's NR by 19-26 % (NRS2 / NRS4: 4K native learned 1.034 ms per Mpx = 8.6 ms
    // vs the harness's 60p graph p95 11.6 ms on the same clip), so a 4K 59.94p plan opened frame generation beside NR and stepped
    // it down at run time. The floor is the default prior (Costs{}.nrMs), not a learned 1080p NrMs (which also sits in c.nrMs).
    // RTX 50 at 4K: 4.0 x 3.0 = 12.0 ms (>= the 11.6 ms measured). Until LearnCosts counts NR from the graph span.
    // NRS6: the floor only where the prior is measured (RTX 50); elsewhere the learned value x kNrLearnedUnderRead.
    const double nrPrior0 = p.nrMs;
    auto nrMsAt = [&](double mpx) {
        const double nrFloorMs = nrPriorOf(Costs{}.nrMs) * NrSizeScale(mpx);
        if (double learnedNrMs = 0; NrPlanMs(c, mpx, nrDialsRun && r.nrDials.temporal, learnedNrMs))
            return fam.nrMeasured ? std::max(learnedNrMs, nrFloorMs) : learnedNrMs * kNrLearnedUnderRead;
        return nrPrior0 * NrSizeScale(mpx);
    };
    if (nr) p.nrMs = nrMsAt(nrWorkMpx);
    // NRS7 (the user, 12-07): NR priority Performance's size rung (planFg): the preset's size, then each smaller step (by work
    // Mpx). The measured-cost re-plan runs this same code, so over budget at run time lowers NR's size instead of the
    // multiplier. NR priority Visuals, Custom and an older core never move the size.
    if (nrDialsRun && s.nrPriority == NrPriority::Performance) {
        const double presetMpx = nrWorkMpxAt(r.nrDials.size), runMpx = run.nrRunningSize >= 0 ? nrWorkMpxAt(run.nrRunningSize) : 0.0;
        auto add = [&](int z) { const double mpx = nrWorkMpxAt(z); p.nrSteps.push_back({ z, nrMsAt(mpx), runMpx > 0 && mpx > runMpx + 1e-9 }); };
        add(r.nrDials.size);
        for (int z : kNrSizeSteps) if (nrWorkMpxAt(z) < nrWorkMpxAt(p.nrSteps.back().size) - 1e-9 && nrWorkMpxAt(z) <= presetMpx) add(z);
    }
    // deband Auto must never cost a frame generation step, beside the holds and Neural Rendering
    if (debandAuto) {
        const int without = planFg(nr).mult;
        p.debandMs = debandAutoMs;
        if (planFg(nr).mult < without) { deband = false; p.debandMs = 0; r.debandNote = L"off, it would cost a frame generation step"; }
    }
    r.deband = deband;
    const FgPick fg = planFg(nr);
    r.nrCountedMs = nr ? p.nrMs : 0.0;
    if (p.nrStep > 0) {
        r.nrDials.size = p.nrSteps[p.nrStep].size;
        r.cleanNote += std::format(L"; work size {} to keep frame generation at {}x (NR priority: performance)", NrSizeLabel(r.nrDials.size), fg.mult);
    }
    r.multiplier = fg.mult; r.fgMethod = fg.m; r.fgQuality = fg.q; r.stoppedAt = fg.stop;

    // --- the quality upgrade at the same multiplier (Auto quality only)
    if (r.multiplier >= 2 && s.fgQuality == FgQuality::Auto) {
        const Tiers t = TiersOf(r.fgMethod, s.fgQuality, g);
        if (t.upgrade >= 0 && r.fgQuality == t.base) {
            const double up = baseCost(nr) + vsr(p.level) + FgCost(c, r.fgMethod, t.upgrade, r.multiplier, pixFg) + show(r.multiplier) + lineMs(r.multiplier) + routeMs;
            if (up <= r.budgetMs - kHighSpareMs) { r.fgQuality = t.upgrade; r.qualityNote = std::format(L"{} ({:.1f} ms of {:.1f}, 3 ms spare)", QualityName(r.fgMethod, t.upgrade), up, r.budgetMs); }
            else r.qualityNote = std::format(L"{} ({} at {}x would take {:.1f} of {:.1f} ms; it needs 3 ms spare)", QualityName(r.fgMethod, t.base),
                                             QualityName(r.fgMethod, t.upgrade), r.multiplier, up, r.budgetMs);
        } else r.qualityNote = QualityName(r.fgMethod, r.fgQuality);
    } else if (r.multiplier >= 2) r.qualityNote = std::wstring(QualityName(r.fgMethod, r.fgQuality)) + L" (your choice)";

    // P801 (C2): the FG ladder's code 5 = Auto's deband off, the last per-frame-cost rung. After frame generation and its quality are
    // planned (the freed time never raises them: LadderUpCapNext needs the same FG plan) and before fixedCost; a pinned deband keeps it
    // P809: not under the battery Light profile (it turns the deband off below anyway: code 5 would plan the same graph and give up once)
    if (run.ladderUpCap >= kLadderUpCapMax && deband && s.deband == kAuto && !(d.battery && s.onBattery == BatteryMode::Light)) {
        deband = false; p.debandMs = 0; r.deband = false; r.debandNote = L"off for now, to keep the frame rate";
    }

    // --- the rest goes to VSR (Auto): raise 1 -> 4 while it fits; frame generation is never lowered for it
    r.routeMs = r.multiplier >= 2 ? routeMs : 0.0;
    const double fixedCost = baseCost(nr) + FgCost(c, r.fgMethod, r.fgQuality, r.multiplier, pixFg) + show(r.multiplier) + lineMs(r.multiplier) + r.routeMs;
    const std::wstring mname = UpscalerName(method, 0, r.animeModel);
    if (s.sharper == kAuto) {
        if (!atOutput) {
            // with frame generation the cut guard's test runs too (added to the plan below): every preset's fill counts it,
            // so a raised level never takes its plan over the budget
            const double guardMs = r.multiplier >= 2 ? c.guardScore * c.card : 0.0;
            // P324: the guard's optical flow is reserved before the fill (it guards against garbled cuts; the last VSR
            // level is a small sharpness step), when it fits at the starting level (with the running graph's hold)
            const double flowMs = r.multiplier >= 2 && g.rtx() ? c.guardFlow * c.card : 0.0;
            const double keepMs = run.guardFlowRunning == 1 ? kGuardFlowHoldMs : 0.0;
            const double flowRes = rtxSr && flowMs > 0 && fixedCost + guardMs + flowMs + vsr(p.level) <= r.budgetMs + keepMs ? flowMs : 0.0;
            // P676: the ladder's per-frame-cost cap (Auto's level only; a pinned level never reaches here)
            const int lvMax = run.ladderUpCap >= 2 ? std::max(1, 5 - std::min(run.ladderUpCap, 4)) : 4;   // P801: codes 4 and 5 keep level 1
            if (rtxSr) while (p.level < lvMax && fixedCost + guardMs + flowRes + vsr(p.level + 1) <= r.budgetMs) ++p.level;
            if (rtxSr && p.level > lvMax) p.level = lvMax;
            r.sharperNote = rtxSr ? std::format(L"level {}, to {}x{}", p.level, upW, upH) : std::format(L"{} to {}x{}", mname, upW, upH);
        } else if (scale > kEnlargeFrom) {
            r.sharperNote = std::format(L"off, the video already fills the {}x{} screen", d.width, d.height);
        } else if (lowBitrate && rtxSr) {
            // artifact reduction of a low-bitrate picture already at the output size measured no closer to the original
            // than the picture as it is (-0.44 to +0.12 dB, RTX 5090, 2026-12-02): Auto leaves it off; the user's level applies
            r.sharperNote = std::format(L"off, the video is already {}x{} ({}; artifact reduction measured no closer to the original)", src.w, src.h, rateNote);
        } else {
            r.sharperNote = std::format(L"off, the video is already {}x{} ({})", src.w, src.h, rateNote);
        }
    } else if (s.sharper == kOff) r.sharperNote = L"off";
    else r.sharperNote = !srOn ? L"off, artifact reduction needs RTX VSR" : atOutput ? std::format(L"artifact reduction level {}", p.level)
                       : rtxSr ? std::format(L"level {}, to {}x{}", p.level, upW, upH) : std::format(L"{} to {}x{}", mname, upW, upH);
    r.sr = srOn; r.srLevel = srOn ? p.level : 0; r.artifactReduction = srOn && atOutput;
    if (r.artifactReduction) r.srFamily = int(VsrStyle::Standard);
    r.outW = srOn && !atOutput ? upW : src.w; r.outH = srOn && !atOutput ? upH : src.h;
    r.predictedMs = fixedCost + vsr(p.level);
    // P597 (B): the running tier kept only because rung 2 carries it: its true plan (the fit test with the fixed-refresh spare) misses
    if (r.multiplier >= 2 && Rung2Carries(run, r.fgMethod, r.fgQuality, r.multiplier)) {
        const double trueCost = r.predictedMs + c.guardScore * c.card;
        r.rung2Carried = trueCost + (EveryRefresh(d.refreshHz, d.vrr, fps * r.multiplier) ? kFixedRefreshSpareMs : 0.0) > r.budgetMs + TierHoldMs(run, r.fgMethod, r.fgQuality, r.multiplier);
        if (r.rung2Carried) r.qualityNote += std::format(L"; VFG {} per pair on demand (rung 2) instead of a {} graph", QualityName(r.fgMethod, r.fgQuality - 1), QualityName(r.fgMethod, r.fgQuality - 1));
    }
    if (srOn && !atOutput) r.sharperNote += styleNote;
    if (!methodNote.empty()) r.sharperNote += methodNote;
    r.smootherNote = r.multiplier >= 2 ? std::format(L"{} {}x, {:.1f} fps{}", FgMethodLabel(r.fgMethod, g), r.multiplier, fps * r.multiplier,
                                                     r.qualityNote.empty() ? std::wstring() : L", " + r.qualityNote)
                                       : (s.smoother == kOff ? L"off" : L"off, " + r.stoppedAt);
    r.fgNote = r.multiplier >= 2 ? std::format(L"{} ({})", FgMethodLabel(r.fgMethod, g), QualityName(r.fgMethod, r.fgQuality)) : L"off";
    // the cut guard's optical flow (NVIDIA RTX's optical flow engine): with frame generation, when it fits in what is
    // left of the budget; otherwise the guard runs its scene score alone (the fallback)
    if (r.multiplier >= 2) r.predictedMs += c.guardScore * c.card;   // the guard's test always runs with frame generation
    if (r.multiplier >= 2 && g.rtx()) {
        const double flowMs = c.guardFlow * c.card;
        // hysteresis (P324): a running guard with optical flow keeps it unless it is more than kGuardFlowHoldMs over
        // (a guard change rebuilds the graph; a settings swap on the same clip must not flip it 3 -> 1)
        const bool fits = r.predictedMs + flowMs <= r.budgetMs;
        r.guardFlow = fits || (run.guardFlowRunning == 1 && (r.predictedMs + flowMs <= r.budgetMs + kGuardFlowHoldMs || r.rung2Carried));   // P597: a carried plan keeps the running guard (a guard change is a rebuild)
        if (r.guardFlow) r.predictedMs += flowMs;
        r.guardNote = r.guardFlow ? (fits ? std::wstring(L"with optical flow") : std::format(L"with optical flow (kept from the running graph, {:.1f} ms over)", r.predictedMs - r.budgetMs))
                                  : std::format(L"scene score only (optical flow would take {:.1f} ms more)", flowMs);
    } else r.guardNote = r.multiplier >= 2 ? L"scene score only (no NVIDIA optical flow)" : L"";
    if (const int b = s.smoother == kAuto ? builtAt(r.fgMethod, r.multiplier) : 0; b > r.multiplier) r.built = b;   // CAD-4c: part B only where the final method varies k live (outcome gate, builtAt: the same rule as pass 0)
    // on battery (OnBattery = Light): frame generation 2x at most, VSR level 2 at most, no Neural Rendering / deband, SDR to HDR
    // boost Low, the cut guard without optical flow
    if (d.battery && s.onBattery == BatteryMode::Light) {
        if (r.multiplier > 2) { r.multiplier = 2; r.smootherNote = std::format(L"{} 2x (on battery)", FgMethodLabel(r.fgMethod, g)); }
        if (r.sr && r.srLevel > 2) { r.srLevel = 2; r.sharperNote = std::format(L"level 2 (on battery), to {}x{}", r.outW, r.outH); }
        r.stoppedAt = L"on battery: light profile (OnBattery = Same keeps the full one)";
        if (r.deband) { r.deband = false; r.debandNote = L"off (on battery)"; }
        if (r.hdr && (r.hdrBoost == HdrBoost::Medium || r.hdrBoost == HdrBoost::High)) { r.hdrBoost = HdrBoost::Low; r.rtxHdrPeak = kRtxHdrPeakLow; }
        if (r.guardFlow) { r.guardFlow = false; r.guardNote = L"scene score only (on battery)"; }
        r.batteryNote = L"on battery: light profile";
        // P820: the predicted cost describes the plan that runs (it was the pre-clamp plan's, so the FG ladder's base, Decide under
        // the resolved / hold cap, could cost a higher multiplier than every 2x trial). Same terms as fixedCost / VSR / the guard above
        p.debandMs = 0;
        r.predictedMs = baseCost(false) + FgCost(c, r.fgMethod, r.fgQuality, r.multiplier, pixFg) + show(r.multiplier) + lineMs(r.multiplier) + r.routeMs
                      + vsr(r.srLevel) + (r.multiplier >= 2 ? c.guardScore * c.card : 0.0);
    }
    // --- HDR to SDR: decided for the multiplier in use (the filter applies it when the player connects)
    r.coreToneMap = coreTmAt(r.multiplier);
    if (!src.hdr) r.toneMapNote = L"";
    else if (d.hdr) r.toneMapNote = L"none, Windows HDR is on (HDR10 to the renderer)";
    else if (s.hdrToSdr != HdrToSdr::Auto) r.toneMapNote = r.coreToneMap ? L"PushMPC (your choice)" : L"the renderer (your choice)";
    else {
        const double core = c.coreTm4k * pixSrc * c.card, rend = c.rendererTm4k * pixFg * std::max(1, r.multiplier) * c.card;
        const int shown = std::max(1, r.multiplier);
        r.toneMapNote = r.coreToneMap ? std::format(L"PushMPC, {:.2f} ms per source frame (the renderer: {:.2f} ms for {} shown frames)", core, rend, shown)
                                      : std::format(L"the renderer, {:.2f} ms for {} shown frames (PushMPC: {:.2f} ms)", rend, shown, core);
    }
    // P305: Auto's anime upscaler before the driver's Video Super Resolution: the presets decide a lost frame generation step
    if (s.upscaler == Upscaler::Auto && r.srMethod == Upscaler::Anime && r.animeModel >= 0 && (g.has(kCapRtxVsr) || g.has(kCapIvsr))) {
        Gpu gv = g; gv.available &= ~(1u << kCapAnimeSr);   // no recursion: without the anime upscaler this never comes back here
        return AnimeSrOrFgStep(s.preset, std::move(r), PlanWith(s, src, d, costsIn, gv, run));
    }
    return r;
}

// Auto's plan. No RTX VSR: the best upscaler's plan (made without the last resort) gives way to the last resort's where frame generation needs it
inline Choice Decide(const Settings& s, const Source& src, const Display& d, const Costs& costsIn, const Gpu& g = Gpu{}, const Running& run = Running{})
{
    const UpRow& last = UpRowOf(Upscaler::Nis);
    if (s.upscaler != Upscaler::Auto || g.has(kCapRtxVsr)) return PlanWith(s, src, d, costsIn, g, run);
    auto at = [&](const Settings& sp, const Gpu& gp) {
        Choice c = PlanWith(sp, src, d, costsIn, gp, run);
        if (ChooseSharpness(s, c)) c.sharperNote += L", without sharpening";
        return c;
    };
    if (!g.has(kCapFsrSr) || !g.has(last.cap)) return at(s, g);   // only one of the two here
    Gpu gb = g; gb.available &= ~(1u << last.cap);
    Choice better = at(s, gb);
    if (!better.sr || better.srMethod == Upscaler::Anime) return better;
    Settings sl = s; sl.upscaler = last.v;
    return UpscalerOrFgStep(s.preset, run, std::move(better), at(sl, g));
}

} // namespace pm
