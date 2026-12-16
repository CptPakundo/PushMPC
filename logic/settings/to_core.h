// The ONE settings -> pushcore translation (EMASK-A, design notes-emask-1 s4.1): a run's settings + Auto's choice -> PushCoreSettings,
// for every pushcore host (the MPC-HC filter, VapourSynth Enhance + mpv D3D11, the VLC / Kodi bridge). Pure: no OS, no registry;
// the host passes its facts in (CoreIn) and includes routes/dshow/src/PushMpcNrWire.h first (NrFillCore, HdrCurveFillCore). What differs per
// route is DATA (kRoutes, generated from schema/settings.json routes; ForRoute = the route's fixed words over the user's), not code. A
// held word (kHold_*) is a gap a route still has: it would change an Auto-picked picture there: turning one on is a decision of its own.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include "../auto/methods.h"   // Settings, Choice, Display; CoreSrMethod, CoreFg
#include "../auto/policy_set.h"   // the preset's autoOn and share
#include "settings_table.h"
#include "../hdr/sdr_curve.h"

namespace pm {

// the host's facts. features / features2: the loaded core's pushcore_features(2); a host that translates before its core is open
// passes all bits and takes out what the core lacks after (FitCore, core_wire.h)
struct CoreIn {
    RouteId route = kRouteDshow;
    uint32_t features = ~0u, features2 = ~0u;
    const Display* display = nullptr;   // the window's display, by reference (no per-call copy of its name); required
    uint32_t visW = 0, visH = 0;     // the visible source size
    bool hdrOut = false, srcHdr = false;   // the output is presented as HDR; the source is PQ / HLG
    float displayPeak = 0, displayFull = 0;   // the display's light as the host reads it: peak and full frame, cd/m2 (0: none on this route)
    bool subtitleAutoUnlock = false; // pmu::Unlock::SubtitleHoldAuto is not Off
};

// held-frame re-timing (animation drawn on twos / threes): with frame generation, unless Animation is Off. Auto (1): pushcore runs
// its route only while held drawings are found (HeldFrames.h RouteGate), else the held-frame and live flash tests; On (2): from the
// full graph's first frame (never on the quick-start graph, round 8). wait: the caller takes a pair's outputs late (pushcore's
// look-ahead); pin: a caller's fixed held_frames (1 / 2; 0 = from Animation). P40 / P51 (the user's decisions 2026-12-03):
// Animation Off keeps the live flash / impact hold on near-still shots (HoldPlan.h StillBefore) only with Flash protection On
// (heldFrames 3 runs that test alone). The animation mode and the holds come with it (pushcore plans holds only with heldFrames)
template <class P> inline void HeldFill(P& p, const Settings& s, const Choice& c, uint32_t f, bool wait = true, int pin = 0)
{
    if (!wait) p.grainRemoval = 0;   // its merge waits for the next source frame too
    const bool can = (f & PUSHCORE_FEATURE_HELD_FRAMES) && p.multiplier > 1 && s.enable;
    p.heldFrames = !can ? 0 : pin > 0 ? std::clamp(pin, 1, 2) : wait && s.animation != kOff ? (s.animation == kAuto ? 1 : 2) : 0;
    p.animationMode = 0; p.holdFlags = 0;
    if ((f & PUSHCORE_FEATURE_ANIME_HOLD) && p.heldFrames) { p.animationMode = c.animMode; p.holdFlags = c.holdFlags; }
    constexpr uint32_t kLiveHold = PUSHCORE_HOLD_TRANSIENTS | PUSHCORE_HOLD_LIVE_TRANSIENTS;
    if (!p.heldFrames && can && wait && pin == 0 && s.animation == kOff && (f & PUSHCORE_FEATURE_FLASH_ONLY) && (f & PUSHCORE_FEATURE_ANIME_HOLD) &&
        (c.holdFlags & kLiveHold) == kLiveHold) {
        p.heldFrames = PUSHCORE_HELD_FLASH_ONLY; p.animationMode = PUSHCORE_ANIM_FULL; p.holdFlags = kLiveHold;
    }
}

// P = PushCoreSettings or a host's extension of it (the filter's PlanSettings carries part B's plan)
template <class P> inline P ToCore(const Settings& s, const Choice& c, const CoreIn& in)
{
    const Route& r = kRoutes[in.route];
    const auto coreTarget = [](UpscaleTarget t) { return t == UpscaleTarget::P1440 ? PUSHCORE_SR_TARGET_1440P : t == UpscaleTarget::K5 ? PUSHCORE_SR_TARGET_5K : PUSHCORE_SR_TARGET_4K; };
    const uint32_t f = in.features, f2 = in.features2;
    P p{}; std::memset(static_cast<void*>(&p), 0, sizeof(p));   // padding too: hosts compare the settings bytes
    p.structSize = sizeof(PushCoreSettings);
    p.source = PUSHCORE_SETTINGS_PUSHMPC;
    p.multiplier = 1; p.srQuality = 2; p.srTarget = r.callerTarget ? coreTarget(s.target) : PUSHCORE_SR_TARGET_4K; p.vfgQuality = 1;
    p.srFamily = PUSHCORE_SR_FAMILY_STANDARD; p.deband = 0; p.debandStrength = uint32_t(s.debandStrength);
    p.fgBackend = PUSHCORE_FG_VFG; p.fgTier = 1; p.srMethod = PUSHCORE_SR_METHOD_RTX; p.cutGuard = 1; p.fgLite = 0;
    NrLook(s, p.nrTone, p.nrStructure);
    if (!s.enable) return p;   // everything off: frames pass through pushcore unchanged
    if (r.stages & settings::kStage_sr) {   // a route without the upscaler keeps the defaults above: a class change alone reloads nothing
        p.sr = c.sr ? 1 : 0;
        p.srQuality = c.srLevel >= 1 ? uint32_t(c.srLevel) : 2u;
        p.srFamily = c.sr && c.srMethod == Upscaler::Rtx ? uint32_t(std::clamp(c.srFamily, 0, 2)) : PUSHCORE_SR_FAMILY_STANDARD;
        // the anime upscaler with its model on a core that has it; without a model (or that core): RTX VSR
        const bool anime = c.srMethod == Upscaler::Anime && c.animeModel >= 0 && (f & PUSHCORE_FEATURE_ANIME_SR);
        p.srMethod = anime ? PUSHCORE_SR_METHOD_PMML : c.srMethod == Upscaler::Anime ? PUSHCORE_SR_METHOD_RTX : CoreSrMethod(c.srMethod);
        if (anime) p.animeSrModel = uint32_t(c.animeModel);
        if (!r.callerTarget) {
            UpscaleTarget t = ResolvedTarget(s.target, in.display->height);
            constexpr uint32_t kUhdW = 3840, kUhdH = 2160;   // a source above 4K gets the 5K target: never a downscale
            if (c.artifactReduction) t = in.visH > kUhdH || in.visW > kUhdW ? UpscaleTarget::K5 : UpscaleTarget::K4;
            p.srTarget = coreTarget(t);
        }
    }
    p.deband = c.deband ? 1 : 0;
    p.debandStrength = uint32_t(std::clamp(c.debandStrength, 0, int(PUSHCORE_DEBAND_ANIME)));   // 3 = the anime preset (FitCore below)
    p.multiplier = uint32_t(std::clamp(c.multiplier, 1, CapsOf(f).Max()));   // part B (the built multiplier + its plan): a plan-carrying P only
    if constexpr (requires (P& q) { q.plan; }) { if (!(r.holds & settings::kHold_builtMult)) AskMultOf(p, c, CapsOf(f).Max()); }
    p.fgBackend = CoreFg(c.fgMethod, int(p.multiplier));
    p.vfgQuality = c.fgMethod == FgMethod::Vfg ? uint32_t(std::clamp(c.fgQuality, 0, 2)) : 1u;
    p.fgTier = c.fgMethod == FgMethod::PushFlow ? uint32_t(std::clamp(c.fgQuality, 0, 2)) : 1u;
    p.fgLite = c.fgMethod == FgMethod::Dlssg && c.fgQuality == kDlssgLiteQ ? 1 : 0;   // RTX 50 performance mode / RTX 30 port preset C
    p.nr = c.nr ? 1 : 0;
    // an Auto preset's dials (Custom: NrLook above); a core without the dials: the engine's default look (W3d, Decide's note says so)
    NrFillCore(p, c.nrAuto, c.nrDials, c.nrCoreDials && (f2 & PUSHCORE_FEATURE2_NR_DIALS) != 0);
    HdrCurveFillCore(p, s, in.displayPeak);   // Veyra's HDR curve: the user's Display peak, else the display's reading
    wire::Fill(p, c.wire.v);   // every pinned wire row (Auto sends nothing; the core gates)
    p.videoHdr = c.hdr && !c.hdrItm && in.hdrOut && !in.srcHdr ? 1 : 0;
    // PushMPC's own curve: one stage of the core, except on a route that draws its own output conversion ("present": the curve is fused into it)
    if (c.hdr && c.hdrItm && in.hdrOut && !in.srcHdr && !(r.stages & settings::kStage_present)) {
        const float peak = s.displayPeak > 0 ? float(s.displayPeak) : in.displayPeak;   // the user's Display peak wins, as everywhere
        const hdr::SdrCurve k = hdr::SdrCurveFor(BoostTimes(c.hdrBoost), peak, std::min(in.displayFull, peak), s.sdrGamma24);
        p.extMask |= PUSHCORE_EXT_SDR_CURVE;
        p.sdrCurveWhite = k.white; p.sdrCurveGain = k.gain; p.sdrCurveGamma = k.gamma; p.sdrCurveAverage = c.hdrLimit ? k.average : 0.0f;
    }
    p.videoHdrPeak = uint32_t(c.rtxHdrPeak);   // HDR boost: RTX Video HDR's peak
    // Subtitle Hold and "Steady logos" (Live HUD Lock): only with frame generation; Auto = held only while found
    const policy::Policy& pol = policy::OrderOf(s.preset).policy;   // Auto without the core's gate: the preset's autoOn
    const auto sw = [&](int v, int row) { return AutoSwitch(v, policy::AutoOn(pol, settings::kTable[row].field), AutoGated(row, f, in.subtitleAutoUnlock)); };
    // the preset's share of a source frame, for the core's own stages: sent only where it is not the core's default
    if (const long share = std::max(1l, std::lround(policy::NumberOf(pol, policy::Num::Share) * PUSHCORE_BUDGET_SHARE_ONE)); share != PUSHCORE_BUDGET_SHARE_DEFAULT) { p.budgetShare = uint32_t(share); p.extMask |= PUSHCORE_EXT_BUDGET_SHARE; }
    p.subtitleHold = (f & PUSHCORE_FEATURE_SUBTITLE_HOLD) && p.multiplier > 1 ? sw(s.subtitleHold, settings::kRow_subtitleHold) : 0;
    p.hudLock = p.multiplier > 1 ? sw(s.hudLock, settings::kRow_hudLock) : 0;   // FitCore drops it on a core without the lock
    // film-grain removal; 0 for a core without it
    p.grainRemoval = (f2 & PUSHCORE_FEATURE2_GRAIN) ? c.grainRemoval : 0;
    p.grainStrength = float(c.grainStrength);
    HeldFill(p, s, c, f);
    FitCore(p, f, f2);
    return p;
}

} // namespace pm
