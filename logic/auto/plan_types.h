// logic/auto/plan_types.h - the plan's facts and result: what Auto's Decide is given about one run (the display, the source, the
// held-frame route's measured work) and what it answers (Choice), with the bitrate constants its rules read (the budget and the cadence: cadence.h). Plain
// data: no OS call, GPU or clock. Who fills them: the hosts (Display: QueryDisplay in platform/display/reader.h, the VapourSynth
// and mpv readers); the settings are logic/settings/settings.h, the GPU logic/auto/caps.h, the costs logic/auto/costs.h.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>
#include "row_cost.h"           // ShownPlan
#include "../settings/settings.h"
#include "cadence.h"   // the cadence rule and the budget constants
#include "sizes.h"     // SrWay
#include "../content/content_detect.h"   // DrawnPolicy: what drawn / drawn CG get

namespace pm {

// what the facts are before a host has read them
inline constexpr double kDesktopHz = 60.0, kFilmFps = 23.976;
inline constexpr uint32_t kFullHdW = 1920, kFullHdH = 1080;
inline constexpr double kSameHz = 0.01;        // two reads of one mode's rate

// ------------------------------------------------------------------------------------------------ inputs
struct Display {
    std::wstring name = L"display";   // monitor friendly name
    double refreshHz = kDesktopHz;          // exact rational rate of the mode
    uint32_t width = kFullHdW, height = kFullHdH; // desktop mode
    bool hdr = false;                 // Windows HDR (advanced colour) on for this display
    bool refreshRead = false, hdrRead = false;   // OSD-M7d: refresh / HDR state + bits came from their own query (false: defaults)
    int bitsPerColor = 0;             // OSD-M7b: the link's bits per colour channel (same advanced-colour call; 0 = unknown)
    bool vrr = false;                 // variable refresh active for MPC-HC's window (detected, or the user's override)
    bool vrrKnown = false;            // false: could not be determined (fixed refresh assumed)
    std::wstring vrrHow;              // how vrr was decided (status line)
    bool vrrCapable = false;          // the display can do G-SYNC / VRR in this mode (NVIDIA), whatever the profile says
    int vrrReach = -1;                // OSD-F1: the driver setting that applies to this player (vrr::WinReach): 0 off, 1 fullscreen only, 2 also windowed; -1 = the user's override / not read
    bool battery = false;             // the system runs on battery (GetSystemPowerStatus)
    bool fullscreen = false;          // the player's window covers its monitor (no desktop composition); false = windowed or unknown
    bool KnownSdr() const { return hdrRead && !hdr; }   // F04-31: read, and not in HDR; unread: a host that cannot tell, where a pinned SDR to HDR On stands
    bool operator==(const Display& o) const { return name == o.name && std::fabs(refreshHz - o.refreshHz) < kSameHz && width == o.width && height == o.height && hdr == o.hdr && KnownSdr() == o.KnownSdr() && vrr == o.vrr && battery == o.battery && fullscreen == o.fullscreen; }
};
// The armed held-frame route's own GPU work (round 6): pushcore's measured route block (PushCoreStats), outside the graph's stage costs that fgScale / base4k learn from. Per kind the median
// per event (ms; <= 0 = not measured) and the share of the source frames it runs on (0..1): the held-frame / flash test
// on every queued frame, the source repair on the frames it repairs, the hold compose on the pairs it composes.
struct RouteCost {
    double testMs = -1, repairMs = -1, composeMs = -1;
    double repairShare = 0, composeShare = 0;
    // round 12b: the measured hold compose carried line-art protection (pushcore's stage block measured composeLine).
    // Line art is composed inside the hold compose, on every generated frame of a composed pair, so composeMs x
    // composeShare counts it already; Decide then leaves out its line-art prior (lineMs), which counted it a second time
    // (mpcfix F2L, window 9: 0.49 ms per source frame in the route term beside the 1.8 ms prior at 10x). Set by the hosts'
    // one reader (PushMpcRouteCost.h RouteCostFromStats); false for a core without the stage block.
    bool lineInCompose = false;
};
// What the route adds per source frame on average. FG admission and Auto both predict a sustained rate (the presenter's
// queue absorbs a single slow frame; the stage costs beside it are medians too), so each kind counts its median times
// the share of frames it runs on; 0 when nothing is measured. Kept apart from the learned costs: a measurement of this
// stream in this route state, never stored, never folded into fgScale or base4k. FG admission adds it to its prediction;
// Decide counts it in every plan with frame generation (round 10, the user's "Count the cost"; Choice.routeMs).
inline double RouteMeanMs(const RouteCost& r)
{
    auto share = [](double s) { return std::isfinite(s) ? std::clamp(s, 0.0, 1.0) : 0.0; };
    auto ms = [](double v) { return v > 0 && std::isfinite(v) ? v : 0.0; };
    return ms(r.testMs) + ms(r.repairMs) * share(r.repairShare) + ms(r.composeMs) * share(r.composeShare);
}
// Round 12b: the term counts the line-art compose (the compose carried line art and its part of the term is measured):
// Decide leaves out the line-art prior then (RouteCost.lineInCompose)
inline bool RouteCountsLineArt(const RouteCost& r)
{
    return r.lineInCompose && r.composeMs > 0 && std::isfinite(r.composeMs) && std::isfinite(r.composeShare) && r.composeShare > 0;
}
struct Source {
    uint32_t w = kFullHdW, h = kFullHdH;
    double fps = kFilmFps;    // in stream time (playback rate included); the PLAN cadence = StepTracker::Plan, the fastest seen (whichever part plays)
    bool hdr = false;         // PQ / HLG
    double bppEq = -1;        // H.264-equivalent bits per pixel per frame (< 0 = unknown)
    bool tenBit = false;      // P010 input (10-bit)
    int contentClass = 0;     // ContentDetect's class of the picture now (pushmpc/content_detect.h: 0 measuring, 1 hand-drawn
                              // animation, 2 3D CG animation, 3 live action, 4 game footage), measured per shot with hysteresis
    float contentConf = 0;    // its smoothed probability
    bool contentCg = false;   // drawn, and rendered 3D CG (cel-shaded / toon-rendered) rather than hand-drawn (ContentDetect)
    int showChoice = -1;      // the user's own mode for this show (0 Full, 1 Camera only, 2 Off; -1 none): a preference, not detection
    bool atOnce = false;      // the player shows every picture at once: what needs the one after it (grain removal) does not run
    RouteCost route;          // the held-frame route's measured work while it is armed (nothing measured / not armed: no term)
    double cad[4] = {}; size_t nCad = 0;   // CAD-3b5: the seen cadences (fps, rate included; StepTracker::seen); none = part A. fps is their fastest, so Decide's multiplier is the smallest k (CAD-4f)
    int nrCut = 0;            // W3c, Neural Rendering Auto (NrCutHold): 0 none, 1 NR held on until the next scene cut (the
                              // measured hand-drawn switch-off waits for it), 2 off since that cut (until an input change / new file)
};
// What runs now, for Decide's hysteresis and the FG ladder's word. The host fills it from the applied settings on every decision;
// the defaults = nothing runs: Decide plans from scratch.
struct Running {
    // P583 (E): the frame generation tier (TierHoldMs): method (FgMethod as int, 0 = none), quality (as Choice::fgQuality), built multiplier
    int fgRunningMethod = 0, fgRunningQ = -1, fgRunningMult = 0;
    bool rung2Loaded = false;    // P597: the running VFG graph has rung 2 (the fast model, quality-1 per pair, live) loaded
    // P676 (B1): the FG ladder's per-frame-cost cap on Auto's own choices; pinned values ignore it. Nested codes, larger = cheaper:
    // 0 no cap, 1 Auto's anime upscaler off (the driver / shader upscaler instead), 2..4 also RTX VSR level at most 3..1 (clamped at
    // the fill, after frame generation is planned), 5 also Auto's deband off (P801, the last rung; after frame generation is planned)
    int ladderUpCap = 0;
    // Auto's multiplier never goes below it, the rest is per-frame cost; a pinned multiplier ignores it. 0 = none. The FG ladder half's k while its cap is on
    // and the P603/P607 latch holds (CAD-23), or the count a film is watched at (step/count.h HeldAt)
    int countFloor = 0;
    // NRS7: NR's work size (PushCoreSettings.nrSize, -1 = no NR running / unknown): NR priority Performance needs kNrSizeUpSpareMs
    // more to plan a size above it, with no FG tier hold and no margin waiver (so a raise does not bounce)
    int nrRunningSize = -1;
    // ruling S8c-1: the FG ladder's half is on (its cap, no swap latch): the re-plan keeps the running non-multiplier tiers, so the
    // half lands as the live multiplier change
    bool halfHold = false;
    // whether what runs shows an ordinary film in HDR (count.h PlanCount), -1 = nothing runs, or it may change: the player was told of the signal when the film opened, so Auto does not take back there what it said
    int hdrRuns = -1;
    bool countHeld = false;   // countFloor is the count that runs and Settings.autoCap too, no limit of a late film (step/count.h): for the note why it makes no more
};

// ------------------------------------------------------------------------------------------------ the result
// why the method that runs makes no more: the count that does not go any more (0: it makes its most), the highest that does, over the refresh
struct FgSearch { int stopAt = 0, lastFit = 1; bool overRefresh = false; };
struct Choice {               // resolved values for pushcore and the filter
    bool sr = false; int srLevel = 0; bool artifactReduction = false; uint32_t outW = 0, outH = 0;
    bool coreToneMap = false;            // HDR source, Windows HDR off: PushMPC tone-maps it to SDR (else the renderer); connect time
    std::wstring toneMapNote;
    int srFamily = 0;         // VsrStyle actually used (Standard for artifact reduction)
    Upscaler srMethod = Upscaler::Rtx; SrWay srWay = SrWay::Once;   // srWay: the optional way it enlarges by (methods.h PickSrWay)
    int animeModel = -1;      // srMethod Anime: the model (anime_sr.h index = PUSHCORE_ANIME_SR_*)
    std::wstring animeSrNote; bool animeOffered = false;   // what Auto made of the anime upscalers; whether one could be taken
    int costCode = 0;         // F04-26: the ladder's cost code this plan was made at (Running.ladderUpCap, or the deeper one a pin walk took it at): LadderCostNext steps from it
    int multiplier = 1; bool nr = false; bool hdr = false; bool hdrItm = false; int built = 0;   // built: part B graph multiplier when > multiplier (cadence.h BuiltMult), else part A
    bool nrAuto = false;      // NR runs as one of its Auto presets: pushcore gets nrDials (core_fill.h NrFillCore); Custom: false
    NrDials nrDials = NrPresetDials(NrPreset::Balanced);
    bool nrCoreDials = true;  // W3d: Gpu.nrDials as Decide saw it (false: an Auto preset runs the engine's default look, NrFillCore)
    HdrBoost hdrBoost = HdrBoost::Off;   // resolved boost (never Auto): PushMPC's curve M, or RTX Video HDR's peak
    int rtxHdrPeak = 0;                  // RTX Video HDR peakNits for the boost (the preset's numbers); 0: no plan made, the core keeps its own
    bool hdrLimit = true;                // the bright-scene limiter (PushMPC's curve, or on RTX Video HDR's output)
    std::wstring batteryNote;            // "on battery: light profile" when it applies
    FgMethod fgMethod = FgMethod::Vfg;   // the method in use (Auto never)
    std::string fgProvider;              // f03: its plan row's provider (fg_rows.h), the graph's identity with fgMethod
    FgSearch fgSearch;                   // the multiplier search behind stoppedAt, as numbers (a host words them itself)
    bool everyRefresh = false;           // a row that renders any timestep per refresh runs one frame per refresh (multiplier 1)
    double fgRowMs = 0;                  // an engine row's own cost at the plan, on its resource (its pairs when every refresh)
    ShownPlan each;                      // what an engine row does with every picture it shows (caps.h EngineRow.each): whether it runs in this plan
    int fgCandidate = -1;                // which of an engine row's ways it runs in (caps.h EngineRow.from); -1: the row has one
    int fgQuality = 1;        // VFG model 0..2, or PushFlow tier 0..2
    bool deband = false; int debandStrength = 1; wire::Values wire;   // wire: the wire rows' pinned values (Decide's wire::Resolve; kUnset = Auto)
    int grainRemoval = 0;      // pushcore grainRemoval: 0 off, 1 on (pinned), 2 Auto (on while the grain meter has evidence)
    double grainStrength = pm::grain::kStrengthDefault;
    std::wstring grainNote; bool grainKept = false;   // grainKept: asked for, but this player cannot wait for it or its time measured here does not fit: it is off, and the note says so
    bool animation = false;   // treated as animation (Settings.animation On, or Auto: measured as hand-drawn animation)
    bool drawnCg = false;     // Auto: drawn, measured as rendered 3D CG (the fact drawn = "cg": no sign hold, no deband above highBitrate as shipped)
    pushmpc::content::DrawnPolicy policy = pushmpc::content::kPolicyNotDrawn;   // what the drawn treatment includes
    std::wstring animNote;
    int animMode = 0;         // PUSHCORE_ANIM_*: 0 Full, 1 Camera only, 2 Off
    uint32_t holdFlags = 0;   // PUSHCORE_HOLD_* bits (pushcore_abi.h)
    std::wstring animModeNote;
    double predictedMs = 0, budgetMs = 0;
    double nrCountedMs = 0;   // W4a: the Neural Rendering cost the plan counted (0 with NR off)
    bool rung2Carried = false;   // P597 (B): the running VFG tier kept at this multiplier because rung 2 carries its overrun live
    double routeMs = 0;       // of predictedMs: the armed held-frame route's measured work (Source.route; 0 = none; counted since round 10)
    std::wstring smootherNote, sharperNote, cleanNote, hdrNote, debandNote, stoppedAt, fgNote, qualityNote;
    bool sameGraph(const Choice& o) const { return sr == o.sr && srLevel == o.srLevel && srFamily == o.srFamily && multiplier == o.multiplier && nr == o.nr && (!nr || (nrAuto == o.nrAuto && nrDials == o.nrDials)) && hdr == o.hdr && outW == o.outW && outH == o.outH && fgMethod == o.fgMethod && fgProvider == o.fgProvider && fgQuality == o.fgQuality && srMethod == o.srMethod && animeModel == o.animeModel; }
};

// ------------------------------------------------------------------------------------------------ the plan's shared rules
// The bitrate the preset's numbers judge (types.json lowBitrate, highBitrate, debandAnimeLow): H.264-equivalent bits per pixel
// per frame. Blu-ray 1080p H.264 at 25-35 Mbit/s is 0.5-0.7; a web stream 1080p24 at 6 Mbit/s H.264 is 0.12, YouTube AV1 at 2.5 Mbit/s ~0.09
// equivalent; a UHD Blu-ray HEVC at 60 Mbit/s is ~0.68 equivalent, a 4K HEVC web stream at 16.5 Mbit/s 0.19 (at
// 1080p quality, BitsPerPixel). Codec factors in CodecEfficiency.

// CAD-16: a Choice's graph k (the multiplier its graph is built at: part B's built, else the plan's) = the running k the FG ladder holds
template <class C> inline int GraphMultOf(const C& c) { return std::max(c.multiplier, c.built); }
// CAD-3b8: the inverse of ToCore / PlanOf for a Choice rewrite that keeps a graph (the graph that then runs carries its plan):
// plan below the graph (part B) -> multiplier = the plan, built = the graph; else (part A) -> the graph's multiplier, built 0
template <class C> inline void ChoiceMultOf(C& c, uint32_t graph, uint32_t plan) { const bool b = plan && graph > plan; c.multiplier = int(b ? plan : graph); c.built = b ? int(graph) : 0; }
// CAD-6: ToCore's ask from a Choice (moved verbatim from the filter): part B's plan = Choice.multiplier when Choice.built is above it, 0 = part A;
// the graph is built at max(multiplier, built) within 1..ceiling. ChoiceMultOf is its inverse
template <class C> inline uint32_t PlanOf(const C& c) { return c.built > c.multiplier && c.multiplier > 0 ? uint32_t(c.multiplier) : 0u; }
template <class P, class C> inline void AskMultOf(P& p, const C& c, int ceiling) { p.multiplier = uint32_t(std::clamp(GraphMultOf(c), 1, ceiling)); p.plan = PlanOf(c); }
// CAD-4d: the ONE re-gate for a rewrite that keeps the running route (same FG backend): part B survives only while that route
// varies k live (the core's liveMultiplierMax > 0, its one rule liveMultiplierOk; the graph M itself is bounded by Decide's LiveMax
// or is the running one); else part A at the plan's k (the rate the plan wanted), settings and choice together. Plan 0 = ChoiceMultOf.
template <class P, class C> inline void LivePlanOf(P& p, C& c, int liveMax)
{
    if (p.plan && p.multiplier > p.plan && liveMax <= 0) {
        p.multiplier = p.plan;
        p.plan = 0;
    }
    ChoiceMultOf(c, p.multiplier, p.plan);
}
// The deliverer's multiplier (m_mult) from the plan carried with the settings Auto applied, never the core's live per-pair k:
// plan = part B's plan multiplier (Choice.multiplier when Choice.built > it), 0 = part A -> the graph's own (its cap, VPL and
// FG fallbacks included, as before part B); a graph that fell back to no FG (1) paces at 1 either way.
inline uint32_t PlanMult(uint32_t graph, uint32_t plan) { const uint32_t g = graph ? graph : 1; return plan && g > 1 ? plan : g; }
// moved from routes/dshow/src/PushMpcAuto.h (plan row e06): the source bitrate per pixel the plan reads (bppEq)
inline double CodecEfficiency(uint32_t fourcc)
{
    auto is = [&](const char* f) { return fourcc == uint32_t(f[0] | (f[1] << 8) | (f[2] << 16) | (f[3] << 24)); };
    if (is("HEVC") || is("hevc") || is("HVC1") || is("hvc1") || is("HEV1") || is("hev1") || is("H265") || is("x265")) return 1.6;
    if (is("AV01") || is("av01")) return 1.9;
    if (is("VP90") || is("vp90") || is("VP09") || is("vp09")) return 1.5;
    if (is("MPG2") || is("mpg2") || is("mpgv") || fourcc == 0xE06D8026 /* MEDIASUBTYPE_MPEG2_VIDEO Data1 */) return 0.6;
    if (is("WVC1") || is("wvc1") || is("VC-1")) return 0.9;
    return 1.0; // H.264 and anything else
}
inline double BitsPerPixel(double bitsPerSecond, uint32_t w, uint32_t h, double fps, uint32_t fourcc)
{
    if (bitsPerSecond <= 0 || !w || !h || fps <= 0) return -1;
    // normalised to 1080p: a larger picture needs fewer bits per pixel for the same quality (bitrate ~ pixels^0.75, so
    // 4K needs about 2.8x the bits of 1080p, not 4x); the thresholds below are set at 1080p
    const double pix = double(w) * h;
    return bitsPerSecond * CodecEfficiency(fourcc) / (pix * fps) * std::pow(pix / (1920.0 * 1080.0), 0.25);
}
} // namespace pm
