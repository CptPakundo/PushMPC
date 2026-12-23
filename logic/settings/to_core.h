// The ONE settings -> pushcore translation (EMASK-A, design notes-emask-1 s4.1): a run's settings + Auto's choice -> PushCoreSettings,
// for every pushcore host (the MPC-HC filter, VapourSynth Enhance + mpv D3D11, the VLC / Kodi bridge). Pure: no OS, no registry;
// the host passes its facts in (CoreIn). What differs per
// route is DATA (kRoutes, generated from schema/settings.json routes; ForRoute = the route's fixed words over the user's), not code.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include "../auto/methods.h"   // Settings, Choice, Display; CoreSrMethod, CoreFg
#include "../auto/policy_set.h"   // the preset's autoOn and share
#include "core_fill.h"   // NrFillCore, HdrCurveFillCore
#include "settings_table.h"
#include "../hdr/sdr_curve.h"
#include "../picture/areas.h"

namespace pm {

// the host's facts
struct CoreIn {
    RouteId route = kRouteDshow;
    unsigned stages = ~0u;           // settings::kStage_*: of the route's stages, those this stream runs (a bridge without an output size: no upscaler)
    const Display* display = nullptr;   // the window's display, by reference (no per-call copy of its name); required
    uint32_t visW = 0, visH = 0;     // the visible source size
    bool hdrOut = false, srcHdr = false;   // the output is presented as HDR; the source is PQ / HLG
    float displayPeak = 0, displayFull = 0;   // the display's light as the host reads it: peak and full frame, cd/m2 (0: none on this route)
    bool subtitleAutoUnlock = false; // pmu::Unlock::SubtitleHoldAuto is not Off
};

// How many source pictures after its own a pair's pictures may leave the core: held drawings (its look-ahead), film grain removal (merged with the next picture), whatever
// comes next. The one place that knows; a host asks LateBy, and says how long it can wait (HeldFill)
inline constexpr int kLateHeld = 14, kLateGrain = 1;
template <class P> inline int LateBy(const P& p) { return p.heldFrames ? kLateHeld : p.grainRemoval ? kLateGrain : 0; }

// held-frame re-timing (animation drawn on twos / threes): with frame generation, unless Animation is Off. Auto (1): pushcore runs
// its route only while held drawings are found (HeldFrames.h RouteGate), else the held-frame and live flash tests; On (2): from the
// full graph's first frame (never on the quick-start graph, round 8). waits: how many source pictures late the caller takes a pair's
// outputs: what needs longer does not run (grain removal, the re-timing); pin: a caller's fixed held_frames (1 / 2; 0 = from Animation). P40 / P51 (the user's decisions 2026-12-03):
// Animation Off keeps the live flash / impact hold on near-still shots (HoldPlan.h StillBefore) only with Flash protection On
// (heldFrames 3 runs that test alone). The animation mode and the holds come with it (pushcore plans holds only with heldFrames)
template <class P> inline void HeldFill(P& p, const Settings& s, const Choice& c, int waits = kLateHeld, int pin = 0)
{
    const bool wait = waits >= kLateHeld;
    if (waits < kLateGrain) p.grainRemoval = 0;
    const bool can = p.multiplier > 1 && s.enable;
    p.heldFrames = !can ? 0 : pin > 0 ? std::clamp(pin, 1, 2) : wait && s.animation != kOff ? (s.animation == kAuto ? 1 : 2) : 0;
    p.animationMode = 0; p.holdFlags = 0;
    if (p.heldFrames) { p.animationMode = c.animMode; p.holdFlags = c.holdFlags; }
    constexpr uint32_t kLiveHold = PUSHCORE_HOLD_TRANSIENTS | PUSHCORE_HOLD_LIVE_TRANSIENTS;
    if (!p.heldFrames && can && wait && pin == 0 && s.animation == kOff && (c.holdFlags & kLiveHold) == kLiveHold) {
        p.heldFrames = PUSHCORE_HELD_FLASH_ONLY; p.animationMode = PUSHCORE_ANIM_FULL; p.holdFlags = kLiveHold;
    }
}

// PushMPC's SDR to HDR curve in numbers for a verdict on a screen: the user's Display peak wins over the screen's, as everywhere; average 0 = no limiter
inline hdr::SdrCurve CurveOf(const Settings& s, const Choice& c, float displayPeak, float displayFull)
{
    const float peak = s.displayPeak > 0 ? float(s.displayPeak) : displayPeak;
    hdr::SdrCurve k = hdr::SdrCurveFor(BoostTimes(c.hdrBoost), peak, std::min(displayFull, peak), s.sdrGamma24);
    if (!c.hdrLimit) k.average = 0.0f;
    return k;
}

// P = PushCoreSettings or a host's extension of it (the filter's PlanSettings carries part B's plan)
template <class P> inline P ToCore(const Settings& s, const Choice& c, const CoreIn& in)
{
    const Route& r = kRoutes[in.route];
    const unsigned stages = r.stages & in.stages;
    const bool callerTarget = r.callerTarget && (in.stages & settings::kStage_sr);
    const auto coreTarget = [](UpscaleTarget t) { return t == UpscaleTarget::P1440 ? PUSHCORE_SR_TARGET_1440P : t == UpscaleTarget::K5 ? PUSHCORE_SR_TARGET_5K : PUSHCORE_SR_TARGET_4K; };
    P p{}; std::memset(static_cast<void*>(&p), 0, sizeof(p));   // padding too: hosts compare the settings bytes
    p.structSize = sizeof(PushCoreSettings);
    p.source = PUSHCORE_SETTINGS_PUSHMPC;
    p.multiplier = 1; p.srQuality = 2; p.srTarget = callerTarget ? coreTarget(s.target) : PUSHCORE_SR_TARGET_4K; p.vfgQuality = 1;
    p.srFamily = PUSHCORE_SR_FAMILY_STANDARD; p.deband = 0; p.debandStrength = uint32_t(s.debandStrength);
    p.fgBackend = PUSHCORE_FG_VFG; p.fgTier = 1; p.srMethod = PUSHCORE_SR_METHOD_RTX; p.cutGuard = 1; p.fgLite = 0;
    NrLook(s, p.nrTone, p.nrStructure);
    if (!s.enable) return p;   // everything off: frames pass through pushcore unchanged
    if (stages & settings::kStage_sr) {   // a route without the upscaler keeps the defaults above: a class change alone reloads nothing
        p.sr = c.sr ? 1 : 0;
        p.srQuality = c.srLevel >= 1 ? uint32_t(c.srLevel) : 2u;
        p.srFamily = c.sr && c.srMethod == Upscaler::Rtx ? uint32_t(std::clamp(c.srFamily, 0, 2)) : PUSHCORE_SR_FAMILY_STANDARD;
        // the anime upscaler with its model; without one: RTX VSR
        const bool anime = c.srMethod == Upscaler::Anime && c.animeModel >= 0;
        p.srMethod = anime ? PUSHCORE_SR_METHOD_PMML : c.srMethod == Upscaler::Anime ? PUSHCORE_SR_METHOD_RTX : CoreSrMethod(c.srMethod);
        if (anime) p.animeSrModel = uint32_t(c.animeModel);
        if (!callerTarget) {
            UpscaleTarget t = ResolvedTarget(s.target, in.display->height);
            constexpr uint32_t kUhdW = 3840, kUhdH = 2160;   // a source above 4K gets the 5K target: never a downscale
            if (c.artifactReduction) t = in.visH > kUhdH || in.visW > kUhdW ? UpscaleTarget::K5 : UpscaleTarget::K4;
            p.srTarget = coreTarget(t);
        }
    }
    p.deband = c.deband ? 1 : 0;
    p.debandStrength = uint32_t(std::clamp(c.debandStrength, 0, int(PUSHCORE_DEBAND_ANIME)));   // 3 = the anime preset
    p.multiplier = uint32_t(std::clamp(c.multiplier, 1, Caps{}.Max()));   // part B (the built multiplier + its plan): a plan-carrying P only
    if constexpr (requires (P& q) { q.plan; }) AskMultOf(p, c, Caps{}.Max());
    p.fgBackend = CoreFg(c.fgMethod, int(p.multiplier));
    p.vfgQuality = c.fgMethod == FgMethod::Vfg ? uint32_t(std::clamp(c.fgQuality, 0, 2)) : 1u;
    p.fgTier = c.fgMethod == FgMethod::PushFlow ? uint32_t(std::clamp(c.fgQuality, 0, 2)) : 1u;
    p.fgLite = c.fgMethod == FgMethod::Dlssg && c.fgQuality == kDlssgLiteQ ? 1 : 0;   // RTX 50 performance mode / RTX 30 port preset C
    p.nr = c.nr ? 1 : 0;
    // an Auto preset's dials (Custom: NrLook above); a core without the dials: the engine's default look (W3d, Decide's note says so)
    NrFillCore(p, c.nrAuto, c.nrDials, c.nrCoreDials);
    HdrCurveFillCore(p, s, in.displayPeak);   // Veyra's HDR curve: the user's Display peak, else the display's reading
    wire::Fill(p, c.wire.v);   // every pinned wire row (Auto sends nothing; the core gates)
    p.videoHdr = c.hdr && !c.hdrItm && in.hdrOut && !in.srcHdr ? 1 : 0;
    // PushMPC's own curve: one stage of the core, except on a route that draws its own output conversion ("present": the curve is fused into it)
    if (c.hdr && c.hdrItm && in.hdrOut && !in.srcHdr && !(stages & settings::kStage_present)) {
        const hdr::SdrCurve k = CurveOf(s, c, in.displayPeak, in.displayFull);
        p.extMask |= PUSHCORE_EXT_SDR_CURVE;
        p.sdrCurveWhite = k.white; p.sdrCurveGain = k.gain; p.sdrCurveGamma = k.gamma; p.sdrCurveAverage = k.average;
    }
    p.videoHdrPeak = uint32_t(c.rtxHdrPeak);   // HDR boost: RTX Video HDR's peak
    // Subtitle Hold and "Steady logos" (Live HUD Lock): only with frame generation; Auto = held only while found
    const policy::Policy& pol = policy::OrderOf(s.preset).policy;   // Auto without the core's gate: the preset's autoOn
    const auto sw = [&](int v, int row) { return AutoSwitch(v, policy::AutoOn(pol, settings::kTable[row].field), AutoGated(row, in.subtitleAutoUnlock)); };
    // the preset's share of a source frame, for the core's own stages: sent only where it is not the core's default
    if (const long share = std::max(1l, std::lround(policy::NumberOf(pol, policy::Num::Share) * PUSHCORE_BUDGET_SHARE_ONE)); share != PUSHCORE_BUDGET_SHARE_DEFAULT) { p.budgetShare = uint32_t(share); p.extMask |= PUSHCORE_EXT_BUDGET_SHARE; }
    p.subtitleHold = p.multiplier > 1 ? sw(s.subtitleHold, settings::kRow_subtitleHold) : 0;
    p.hudLock = p.multiplier > 1 ? sw(s.hudLock, settings::kRow_hudLock) : 0;
    // the user's areas: only with frame generation, sent when there is one; a list that cannot be read goes without a box, and the core says so
    if (const auto [boxes, unread] = areas::Asked(s.areas, s.areaList); p.multiplier > 1 && (areas::Any(boxes) || unread)) {
        static_assert(sizeof p.areas == sizeof boxes && PUSHCORE_AREAS == areas::kMost);
        std::memcpy(p.areas, &boxes, sizeof boxes); p.extMask |= PUSHCORE_EXT_AREAS;
    }
    p.grainRemoval = c.grainRemoval;
    p.grainStrength = float(c.grainStrength);
    if (s.grainRestore && p.grainRemoval) p.extMask |= PUSHCORE_EXT_GRAIN_BACK;
    HeldFill(p, s, c);
    return p;
}

} // namespace pm
