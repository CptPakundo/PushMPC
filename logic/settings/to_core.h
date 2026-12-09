// The ONE settings -> pushcore translation (EMASK-A, design notes-emask-1 s4.1): a run's settings + Auto's choice -> PushCoreSettings,
// for every pushcore host (the MPC-HC filter, VapourSynth Enhance + mpv D3D11, the VLC / Kodi bridge). Pure: no OS, no registry;
// the host passes its facts in (CoreIn). Needs pm::Settings / Choice / Display and the core-field helpers declared first
// (filter/src/PushMpcAuto.h, PushMpcNrWire.h: every host includes them). What differs per route is DATA (kCoreRoutes), not code.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>

namespace pm {

// a route's view: what its presenter runs and what it fixes. Held words (false) are the gaps a route still has: each would change
// an Auto-picked picture there (Decide can pick it with every row on Auto), so turning one on is the orchestrator's decision
struct CoreRoute {
    const char* id;
    bool liteFg;        // DLSS-G performance mode (Choice fgQuality kDlssgLiteQ); held: full DLSS-G at Auto's multiplier
    bool builtMult;     // part B: the graph at Choice.built + its plan (the host paces by the plan); held: Choice.multiplier
    int hdrToSdr;       // who tone-maps an HDR source on an SDR display: -1 the user's row, else the HdrToSdr word the route fixes
    bool noNr, noSdrToHdr;   // Neural Rendering / SDR to HDR fixed Off
};
enum CoreRouteId { kRouteDshow, kRoutePcHost, kRoutePcBridge };
inline constexpr CoreRoute kCoreRoutes[] = {
    { "dshow",     true,  true,  -1, false, false },   // MPC-HC / MPC-BE filter
    { "pc_host",   true,  false, int(HdrToSdr::PushMpc), false, false },   // VapourSynth Enhance, mpv D3D11 (displayHdr 0)
    { "pc_bridge", false, false, int(HdrToSdr::Player), true, true },      // VLC / Kodi on Windows (HDR10 stays HDR10)
};
// the route's settings: its fixed words over the user's (an in-memory copy; the store is never written)
inline Settings ForRoute(Settings s, CoreRouteId r)
{
    const CoreRoute& k = kCoreRoutes[r];
    if (k.hdrToSdr >= 0) s.hdrToSdr = HdrToSdr(k.hdrToSdr);
    if (k.noNr) s.cleanUp = kOff;
    if (k.noSdrToHdr) s.sdrToHdr = kOff;
    return s;
}
// the host's facts. features / features2: the loaded core's pushcore_features(2); a host that translates before its core is open
// passes all bits and takes out what the core lacks after (FitCore)
struct CoreIn {
    CoreRouteId route = kRouteDshow;
    uint32_t features = ~0u, features2 = ~0u;
    const Display* display = nullptr;   // the window's display, by reference (no per-call copy of its name); required
    uint32_t visW = 0, visH = 0;     // the visible source size
    bool hdrOut = false, srcHdr = false;   // the output is presented as HDR; the source is PQ / HLG
    float displayPeak = 0;           // the display's own peak reading (0: none on this route)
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
    const CoreRoute& r = kCoreRoutes[in.route];
    const uint32_t f = in.features, f2 = in.features2;
    P p{}; std::memset(static_cast<void*>(&p), 0, sizeof(p));   // padding too: hosts compare the settings bytes
    p.structSize = sizeof(PushCoreSettings);
    p.source = PUSHCORE_SETTINGS_PUSHMPC;
    p.multiplier = 1; p.srQuality = 2; p.srTarget = PUSHCORE_SR_TARGET_4K; p.vfgQuality = 1;
    p.srFamily = PUSHCORE_SR_FAMILY_STANDARD; p.deband = 0; p.debandStrength = uint32_t(s.debandStrength);
    p.fgBackend = PUSHCORE_FG_VFG; p.fgTier = 1; p.srMethod = PUSHCORE_SR_METHOD_RTX; p.cutGuard = 1; p.fgLite = 0;
    NrLook(s, p.nrTone, p.nrStructure);
    if (!s.enable) return p;   // everything off: frames pass through pushcore unchanged
    p.sr = c.sr ? 1 : 0;
    p.srQuality = c.srLevel >= 1 ? uint32_t(c.srLevel) : 2u;
    p.srFamily = c.sr && c.srMethod == Upscaler::Rtx ? uint32_t(std::clamp(c.srFamily, 0, 2)) : PUSHCORE_SR_FAMILY_STANDARD;
    // the anime upscaler with its model, DLSS SR: each only on a core that has it; else (or without a model) RTX VSR
    const bool anime = c.srMethod == Upscaler::Anime && c.animeModel >= 0 && (f & PUSHCORE_FEATURE_ANIME_SR);
    p.srMethod = anime ? PUSHCORE_SR_METHOD_PMML : c.srMethod == Upscaler::Anime || (c.srMethod == Upscaler::Dlss && !(f2 & PUSHCORE_FEATURE2_DLSS_SR))
             ? PUSHCORE_SR_METHOD_RTX : CoreSrMethod(c.srMethod);
    if (anime) p.animeSrModel = uint32_t(c.animeModel);
    p.deband = c.deband ? 1 : 0;
    // the anime preset (3) only on cores with PUSHCORE_FEATURE_ANIME_HOLD; an older core gets Medium
    p.debandStrength = c.debandStrength == int(PUSHCORE_DEBAND_ANIME) ? ((f & PUSHCORE_FEATURE_ANIME_HOLD) ? PUSHCORE_DEBAND_ANIME : PUSHCORE_DEBAND_MEDIUM)
                                                     : uint32_t(std::clamp(c.debandStrength, 0, 2));
    UpscaleTarget t = ResolvedTarget(s.target, *in.display);
    constexpr uint32_t kUhdW = 3840, kUhdH = 2160;   // a source above 4K gets the 5K target: never a downscale
    if (c.artifactReduction) t = in.visH > kUhdH || in.visW > kUhdW ? UpscaleTarget::K5 : UpscaleTarget::K4;
    p.srTarget = t == UpscaleTarget::P1440 ? PUSHCORE_SR_TARGET_1440P : t == UpscaleTarget::K5 ? PUSHCORE_SR_TARGET_5K : PUSHCORE_SR_TARGET_4K;
    p.multiplier = uint32_t(std::clamp(c.multiplier, 1, CapsOf(f).Max()));   // part B (the built multiplier + its plan): a plan-carrying P only
    if constexpr (requires (P& q) { q.plan; }) { if (r.builtMult) AskMultOf(p, c, CapsOf(f).Max()); }
    p.fgBackend = CoreFg(c.fgMethod, int(p.multiplier));
    p.vfgQuality = c.fgMethod == FgMethod::Vfg ? uint32_t(std::clamp(c.fgQuality, 0, 2)) : 1u;
    p.fgTier = c.fgMethod == FgMethod::PushFlow ? uint32_t(std::clamp(c.fgQuality, 0, 2)) : 1u;
    p.fgLite = r.liteFg && c.fgMethod == FgMethod::Dlssg && c.fgQuality == kDlssgLiteQ ? 1 : 0;   // RTX 50 performance mode / RTX 30 port preset C
    p.nr = c.nr ? 1 : 0;
    // an Auto preset's dials (Custom: NrLook above); a core without the dials: the engine's default look (W3d, Decide's note says so)
    NrFillCore(p, c.nrAuto, c.nrDials, c.nrCoreDials && (f2 & PUSHCORE_FEATURE2_NR_DIALS) != 0);
    HdrCurveFillCore(p, s, in.displayPeak);   // Veyra's HDR curve: the user's Display peak, else the display's reading
    wire::Fill(p, c.wire.v);   // every pinned wire row (Auto sends nothing; the core gates)
    p.videoHdr = c.hdr && !c.hdrItm && in.hdrOut && !in.srcHdr ? 1 : 0;   // PushMPC's own curve (hdrItm) runs in the MPC-HC filter only
    constexpr int32_t kCutGuardFlow = 3;   // the scene-cut guard with NVIDIA's optical flow (Auto: when it fits the budget)
    p.cutGuard = c.guardFlow ? kCutGuardFlow : 1;
    p.videoHdrPeak = uint32_t(c.rtxHdrPeak);   // HDR boost: RTX Video HDR's peak
    // Subtitle Hold and "Steady logos" (Live HUD Lock): only with frame generation; Auto = held only while found
    p.subtitleHold = (f & PUSHCORE_FEATURE_SUBTITLE_HOLD) && p.multiplier > 1 ? SubtitleHoldValue(s, (f & PUSHCORE_FEATURE_SUBTITLE_HOLD_AUTO) != 0, in.subtitleAutoUnlock) : 0;
    p.hudLock = (f & PUSHCORE_FEATURE_HUD_LOCK) && p.multiplier > 1 ? HudLockValue(s, true) : 0;
    // film-grain removal (settings plumbing: pushcore reads and logs it, no pass acts on it yet); 0 for a core without it
    p.grainRemoval = (f2 & PUSHCORE_FEATURE2_GRAIN) ? c.grainRemoval : 0;
    p.grainStrength = float(c.grainStrength);
    HeldFill(p, s, c, f);
    return p;
}

} // namespace pm
