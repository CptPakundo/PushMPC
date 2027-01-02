// logic/auto/decide.h - PushMPC "Auto": one plan for every host. Pure: no OS call, GPU or clock; the host passes every fact in.
//
// Decide reads the facts (what is animation, what the display and the film are, what the user pinned), lists every way there is to make frames, to
// enlarge, to deband and the sizes of Neural Rendering with what each costs on this PC, and asks the one search (pick.h) which of them to take. The
// preset's `start` list (schema/auto/policy) says what comes before what, the quality file (schema/auto/quality.json) how the methods compare; no
// method, card or maker is preferred here. The answer is put into pushcore's words and the notes. What is not the search's:
//  - a source already at the output size gets no artifact reduction from Auto (measured no closer to the original); the user's own level applies it.
//  - Neural Rendering (setting CleanUp) is never chosen by Auto: off unless the user turns it on (it changes the look of the picture and is very heavy).
//  - SDR to HDR Auto: on when Windows HDR is on for the window's display and the source is SDR: PushMPC's own inverse tone map (BT.2446 method A), or
//    RTX Video HDR where asked for.
//  - Deband Auto: offered for 8-bit SDR sources with a low bitrate and what is drawn by hand; never on 10-bit or HDR.
//  - The VSR style (RTX VSR model family) Auto: High bitrate wherever its files are there (least flicker, closest to the original, measured), else
//    Standard; never Streaming (halos).
//  - HDR to SDR Auto puts the tone map where it is cheaper for the plan: in PushMPC (once per source frame, before frame generation) or in the renderer
//    (once per shown frame).
// The costs are the first estimates of the card (first_costs.json) until they are measured here: pushcore's GPU timings and PushFlow's once-per-card speed
// test (Costs, HKCU\Software\PushMPC\Learned). A first estimate counts with its doubt (pick.h Counts).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>
#include "candidates.h"   // the ways a host's engine row runs in
#include "caps.h"         // Gpu, Caps: what the GPU and the loaded core can do; the per-family / per-method table
#include "methods.h"      // the upscalers and the frame generation methods: rows, orders, tiers, names; the anime upscalers' pick (anime_sr.h)
#include "fg_rows.h"      // f03: the frame generation plan's rows, one per fg.method provider
#include "nr_cost.h"      // Neural Rendering's work sizes and cost
#include "pick.h"         // the one search
#include "plan_costs.h"   // Costs: this run's copy of the priors, what a measurement teaches it
#include "plan_types.h"   // Display, Source, Running, Choice, the budget and bitrate constants (and the settings)
#include "policy_set.h"   // S12: the loaded policy set (OrderOf)
#include "sizes.h"        // Pix, Even, the upscale targets
#include "../../base/utf8.h"   // S24: a preset's name (UTF-8 data) in the notes

namespace pm {

// The plan words its notes through Tx::F(format, args...) (the formatter is a type argument, so the plan core needs no <format>):
// PlanText (decide_text.h) for the hosts that show the notes; every plan function below takes it as its first template argument.
// NoText: a host that words its own line from the Choice's numbers (portable_k.h)
struct PlanText;
struct NoText { template <class... A> static std::wstring F(const wchar_t*, A&&...) { return {}; } };

// Flash / impact protection (HoldTransients) is OFF in Auto (the user's decision, 2026-12-03: interpolation always runs;
// before, 2026-11-26 to 12-03, it was on for every video). HoldTransients = On restores that behaviour exactly: flashes,
// impact and inserted frames held whole on every video (live action: the still-shot test) and Animation Off's flash test
// (heldFrames 3). The scene-cut guard is separate; with Flash protection Off it interpolates a brightness step inside the
// same shot (P55, VfgShotChange.hlsl), with it On it cuts there as before.
// Pop-in protection (HoldUnexplained, P55, the user's decision 2026-12-03 "separate switch, keep on"): on animation,
// objects no motion explains (smears, objects that appear) are shown as drawn. Its own switch, ON in Auto; before P55
// it rode on Flash protection, so turning that off (b3770df) had removed it.
// Line-art protection is OFF in Auto (P27, 2026-12-03): its per-pixel test compares each generated frame with the nearest
// real frame warped by the camera only, so a character moving against the camera had its in-between outlines replaced
// by flat colour (the Animation On "wet paint" garble; the user's blind pair picked it off). LineArt = On still turns it on.
// These Auto values are data (types.json autoOn, the shipped set: holdUnexplained, and lineart.hold on what is drawn by hand; holdTransients and lineArt off; a
// preset's autoOn / autoOff). lineart.hold (the type; the hold has no setting of its own), item 4: the sign hold (typeset signs, burned-in lines and credits standing over a pan) on animation.
// Film-grain removal: Auto is off as shipped (grainRemoval in no autoOn) until it is proven never worse on clean film. Where it runs the plan counts it, and a measured time that does not fit takes it off (GrainFits). A preset that
// names it in autoOn gets pushcore's own Auto (2: on while the meter has evidence); a pinned On / Off wins.
// What a way of the search stands for here: the frames method's row and quality, or the upscaler with its level, model and way to enlarge, or a size of Neural
// Rendering. ms: what it costs at that many shown pictures
struct Meant { std::function<pick::Ms(int)> ms; FgRow fg{}; int q = 0; Upscaler up = Upscaler::Auto; int level = 0, model = -1; SrWay path = SrWay::Once; int size = kNrSizeRealtime; };
struct Weighed { std::string type, method, level; int frames = 1; double ms = 0; };   // a method the plan may take, and what it costs in the plan that has to take it
struct WayList {
    pick::Ask ask; std::vector<Meant> means;   // one per way, in order
    void add(pick::Way w, Meant m) { ask.ways.push_back(std::move(w)); means.push_back(std::move(m)); }
    const Meant& of(const pick::Way& w) const { for (size_t i = 0; i < ask.ways.size(); ++i) if (ask.ways[i].is(w)) return means[i]; static const Meant none{}; return none; }
    // each method that may be taken, once: at the level and count of the best plan with it
    std::vector<Weighed> weighed()
    {
        std::vector<Weighed> all; const std::vector<pick::Pin> was = ask.pins;
        for (const pick::Way& w : ask.ways) if ((w.feature == "fg.method" || w.feature == "upscale.method") && !w.method.empty() && w.why.empty() && std::none_of(all.begin(), all.end(), [&](const Weighed& x) { return x.type == w.feature && x.method == w.method; })) {
            ask.pins = { { w.feature, w.method } };
            const pick::Pick p = pick::Best(ask); const pick::Way* const got = p.plan.of(w.feature); const bool taken = got && got->method == w.method; const int k = std::max(taken ? p.plan.frames : 1, w.most > 1 ? 2 : 1);
            all.push_back({ w.feature, w.method, (taken ? *got : w).level, w.most > 1 ? k : 1, of(taken ? *got : w).ms(k).ms });
        }
        ask.pins = was; return all;
    }
    // frames can be made or not: the ways that cannot be taken in this question wait behind `why`
    void frames(bool on, const char* why) { for (pick::Way& w : ask.ways) if (w.feature == "fg.method" && (w.most > 1) == on) w.why = why; }
};
// a figure with its doubt: `off` counts only where nothing was measured here
inline pick::Ms PriceOf(double ms, double off, bool measured, bool processor = false) { return { ms, measured ? 1.0 : off, false, processor, !measured && off > 1.0 }; }
// the methods of a choice type as the user's own preset orders them (the shipped ones behind its own); empty: no order of the user's, the scores say it
inline std::vector<std::string> OwnOrder(const LadderOrder& o, const char* type, const policy::Facts& f)
{
    std::vector<std::string> out;
    if (const policy::Layer* l = policy::Owner(o.policy, [&](const policy::Layer& x) { return policy::firstRow(x.orders, type, f) != nullptr; }); l && l->base)
        for (const policy::OrderEntry* e : policy::order(o.policy, type, f)) out.push_back(e->provider);
    return out;
}
// the scores' case (quality.h CaseOf): the kind of film (kFilms), how many times larger the picture gets, the bitrate where it is clearly one or the other
inline std::string CaseOf(const policy::Layer& p, const Source& s, bool drawn, bool cg, int outH)
{
    namespace k = pushmpc::content;
    const std::string bits = BitrateFact(p, s.bppEq);
    return quality::CaseOf(drawn ? cg ? "cg" : "drawn" : s.contentClass == k::kLive ? "camera" : s.contentClass == k::kGame ? "game" : "", s.h > 0 && outH > s.h ? quality::Larger(double(outH) / s.h) : "", bits == "unknown" ? "" : bits);
}
// one work size of Neural Rendering and its cost. above: larger than the running one, whose learned costs were taken at the smaller size
struct NrStep { int size; std::string level; double ms; bool above, measured; };
// the words a note gives for a preset's limit (policy.h held): its own, else its kind
inline std::wstring HeldWhy(const policy::Held& h) { return h.note.empty() ? L"the preset's limit" : stored::Wide(h.note); }

// one plan. weighed: only what it would weigh is asked. as: the plan whose frames (method, quality, count) are kept, where the cost ladder's code makes only the rest cheaper (none: the plan is free)
template <class Tx> inline Choice PlanWith(const LadderOrder& ord, const Settings& s, const Source& src, const Display& d, const Costs& costsIn, const Gpu& g, const Running& run, const Choice* as = nullptr, std::vector<Weighed>* weighed = nullptr)
{
    Choice r; r.costCode = run.ladderUpCap; wire::Resolve(s, r.wire.v);   // the wire rows: the user's pinned words (policy values join here, B1)
    Costs c = PlanCosts(costsIn, g); c.srcPix = Pix(src.w, src.h);   // RTX VSR takes as long as its input is large (costs.h vsrWork)
    const double fps = src.fps > 1 ? src.fps : kFilmFps;
    r.budgetMs = policy::BudgetMs(ord.policy, fps);   // the preset's share (data, the same value on every route)
    r.rtxHdrPeak = int(policy::NumberOf(ord.policy, policy::Num::RtxHdrPeakHigh));   // every plan names a peak, also without SDR to HDR
    // --- animation: held drawings are re-timed by pushcore whenever frame generation runs (unless Off)
    if (s.animation == kOff) { r.animation = false; r.animNote = L"off (held drawings are not re-timed)"; }
    else if (s.animation != kAuto) { r.animation = true; r.animNote = L"on"; }
    else if (src.contentClass == 1 && src.contentCg) {
        r.animation = true; r.drawnCg = true;
        r.animNote = Tx::F(L"on, drawn animation measured in the picture ({:.0f} %), rendered 3D CG: held drawings re-timed, no sign hold, line art, anime deband or _DS upscaler", 100.0 * src.contentConf);
    }
    else if (src.contentClass == 1) { r.animation = true; r.animNote = Tx::F(L"on, hand-drawn animation measured in the picture ({:.0f} %)", 100.0 * src.contentConf); }
    else if (src.contentClass > 1) {
        static const wchar_t* kWhat[5] = { L"", L"", L"3D CG animation", L"live action", L"game footage" };
        r.animation = false; r.animNote = Tx::F(L"off, {} measured in the picture ({:.0f} %); held frames are still re-timed", kWhat[src.contentClass], 100.0 * src.contentConf);
    }
    // not decided yet: off (the safe side: line art, sign hold, the anime deband preset and upscaler stay off; held
    // frames are still re-timed by pushcore's own partial-hold gate). The whole-frame held share alone called 4K live
    // action "animation" on 62 % of its run time in the round-2 corpus, so it is no longer a decision input.
    else { r.animation = false; r.animNote = L"Auto, measuring (off until the picture is measured as drawn animation)"; }
    // what the drawn treatment includes (content_detect.h DrawnPolicy): the user's Animation On is hand-drawn's
    r.policy = !r.animation ? pushmpc::content::kPolicyNotDrawn : r.drawnCg ? pushmpc::content::kPolicyDrawnCg : pushmpc::content::kPolicyHandDrawn;
    policy::Facts facts = OrderFacts(g, r.animation, BatteryFact(d, s)); facts.merge(SourceFacts(ord.policy, src, r.animation, r.drawnCg));
    // a pick row on Auto (which engine part does it): the first of its type's order in the preset; the row's first provider is the core's own, so nothing is sent for it
    for (int i = 0; i < wire::kRowCount; ++i) if (const wire::Row& w = wire::kRows[i]; w.implType && r.wire.v[i] == wire::kUnset)
        for (const auto& [m, e] : OrderImpls(ord.types, ord.policy, w.implType, facts))
            if (const auto at = std::find(w.providers, w.providers + w.nProviders, m->provider); at != w.providers + w.nProviders) { if (at != w.providers) r.wire.v[i] = int(at - w.providers) + 1; break; }
    const bool hand = facts["drawn"] == "hand"; const std::string rate = facts["bitrate"]; const bool lowBitrate = rate == "low";
    // --- the animation mode (round 5): the setting, else the user's own choice for this show, else the first of the preset's animation.mode order
    {
        static const wchar_t* kModeName[3] = { L"Full", L"Camera only", L"Off" };
        if (s.animMode >= 0 && s.animMode <= 2) { r.animMode = s.animMode; r.animModeNote = std::wstring(kModeName[r.animMode]); }
        else if (src.showChoice >= 0 && src.showChoice <= 2) { r.animMode = src.showChoice; r.animModeNote = std::wstring(kModeName[r.animMode]) + L", this show's choice"; }
        else { for (const auto& [v, e] : AutoOrder<int>(ord.types, ord.policy, "animation.mode", settings::kWords_animMode, facts)) { r.animMode = v; break; } r.animModeNote = std::wstring(kModeName[r.animMode]) + L" (Auto)"; }
        const auto on = [&](int v, const char* field) { return AutoSwitch(v, policy::AutoOn(ord.policy, field, facts), false) != 0; };   // the preset's autoOn
        const bool trans = on(s.holdTransients, "holdTransients"), popin = on(s.holdUnexplained, "holdUnexplained");   // P55: on animation (the core also checks the drawn evidence per pair)
        const bool line = on(s.lineArt, "lineArt");
        const bool signs = policy::AutoOn(ord.policy, "lineart.hold", facts) && s.lineArt != kOff;   // follows the line-art switch (no page control of its own)
        // the sign hold's text gate follows the measured class (content_detect.h SignGateFor), not the treatment asked for
        const bool strict = pushmpc::content::SignGateFor(src.contentClass, src.contentClass == 1 && src.contentCg) == pushmpc::content::SignGate::Strict;
        r.holdFlags = (trans ? 1u : 0u) | (line ? 2u : 0u) | (signs ? 4u : 0u) | (trans ? 8u : 0u) |
                      (signs && strict ? 32u : 0u) | (popin && r.animation ? 64u : 0u);
    }
    const std::wstring figure = src.bppEq < 0 ? L"" : Tx::F(L" ({:.2f} bits per pixel)", src.bppEq), rateNote = src.bppEq < 0 ? L"bitrate unknown" : stored::Wide(rate) + L" bitrate" + figure;

    // --- the upscaler: the user's choice when this GPU can run it, else the one that runs in its place, with the reason
    const Upscaler usual = UpscalerThatRuns(g, s.upscaler);
    const UpRow& picked = UpRowOf(s.upscaler);

    // --- output size: the target, or the source size (a source at or above the target: artifact reduction)
    const Extent target = g.target.h ? g.target : TargetExtent(s.target, d.height);   // f04: a host that names its own output box, else the setting's
    const double scale = std::min(double(target.w) / src.w, double(target.h) / src.h);
    const bool fillsScreen = !g.target.h && s.target == UpscaleTarget::Screen && d.height < 1440 && std::min(double(d.width) / src.w, double(d.height) / src.h) <= kEnlargeFrom;
    const bool atOutput = scale <= kEnlargeFrom || (fillsScreen && s.sharper == kAuto);
    const bool enlarge = !atOutput && s.sharper != kOff && usual != Upscaler::Off;   // some upscaler runs: which one is the search's
    const Extent out = enlarge ? Enlarged({ src.w, src.h }, target) : Extent{ src.w, src.h };
    const double pixSrc = Pix(src.w, src.h), pixFg = Pix(out.w, out.h);
    const bool core = g.stages & settings::kStage_core, srStage = g.stages & settings::kStage_sr;   // core: pushcore's graph runs: its base work and the cut guard count
    const policy::Held levelHeld = policy::held(ord.types, ord.policy, "upscale.level", facts, s.sharper != kAuto);
    const int levelMost = policy::LevelAt(ord.types, "upscale.level", levelHeld.tier);
    // artifact reduction at the output's own size: the user's level alone (measured no closer to the original)
    const bool clean = atOutput && s.sharper != kOff && s.sharper != kAuto && usual == Upscaler::Rtx && srStage;

    // --- SDR to HDR (display mode first: it is part of the base cost); PushMPC's curve is a pushcore stage (kStage_hdr, f04 H5)
    const bool curve = g.stages & settings::kStage_hdr;
    if (s.sdrToHdr == kOff) { r.hdr = false; r.hdrNote = L"off"; }
    else if (src.hdr) { r.hdr = false; r.hdrNote = L"off, the video is already HDR"; }
    else if (!d.hdr && (s.sdrToHdr == kAuto || d.KnownSdr())) { r.hdr = false; r.hdrNote = L"off, Windows HDR is off"; }   // a pinned On goes off only on a display known to be SDR
    else if (!curve && !g.has(kCapRtxHdr)) { r.hdr = false; r.hdrNote = L"off, no SDR to HDR method runs on this host"; }
    else {
        r.hdr = true;
        // the method: PushMPC's curve where the host runs its stage (the default); RTX Video HDR when asked for and available, or where the curve does not run
        r.hdrItm = curve && !(s.hdrMethod == HdrMethod::Rtx && g.has(kCapRtxHdr));
        // the boost: Auto's is the highest the preset's limits leave (types.json: by bitrate and 10 bit, and on battery)
        std::wstring why;
        r.hdrBoost = s.hdrBoost;
        if (s.hdrBoost == HdrBoost::Auto) { r.hdrBoost = HdrBoost::High; why = src.tenBit ? L", 10-bit source" : L", " + rateNote; }
        if (const policy::Held h = policy::held(ord.types, ord.policy, "hdr.boost", facts, s.hdrBoost != HdrBoost::Auto); h.tier)
            if (const HdrBoost most = FromWord(settings::kWords_hdrBoost, stored::Wide(policy::NativeAt(ord.types, "hdr.boost", h.tier)), r.hdrBoost); r.hdrBoost > most) { r.hdrBoost = most; why = L", " + HeldWhy(h) + (h.row->when.count("bitrate") ? figure : L""); }
        if (r.hdrBoost == HdrBoost::Low || r.hdrBoost == HdrBoost::Medium) r.rtxHdrPeak = int(policy::NumberOf(ord.policy, r.hdrBoost == HdrBoost::Low ? policy::Num::RtxHdrPeakLow : policy::Num::RtxHdrPeakMedium));
        const std::wstring boost = r.hdrBoost == HdrBoost::Off ? L"boost off (SDR at 203 cd/m2)" : std::wstring(L"boost ") + HdrBoostStr(r.hdrBoost) + why;
        std::wstring method = r.hdrItm ? L"PushMPC's curve" : Tx::F(L"RTX Video HDR, peak {} cd/m2", r.rtxHdrPeak);
        if (r.hdrItm && s.hdrMethod == HdrMethod::Rtx) method += L"; RTX Video HDR: " + g.reason[kCapRtxHdr];
        if (curve && !r.hdrItm && r.hdrBoost == HdrBoost::Off) method = L"PushMPC's curve (boost off)";
        if (curve && r.hdrBoost == HdrBoost::Off) r.hdrItm = true;   // Off: the direct mapping, the same on every GPU whose host runs the curve
        r.hdrLimit = s.hdrLimit && r.hdrBoost != HdrBoost::Off;
        r.hdrNote = std::wstring(s.sdrToHdr == kAuto ? L"on, Windows HDR is on" : L"on") + L" (" + method + L", " + boost
                  + (r.hdrBoost == HdrBoost::Off ? L"" : r.hdrLimit ? L", bright scenes limited" : L", no bright-scene limit") + L")";
    }

    // --- HDR to SDR (an HDR source with Windows HDR off): who tone-maps, and the renderer's work per shown frame
    const bool hdrToSdr = src.hdr && !d.hdr;
    const auto coreTm = [&](int k) { return hdrToSdr && (s.hdrToSdr == HdrToSdr::PushMpc || (s.hdrToSdr == HdrToSdr::Auto && CoreToneMapCheaper(c, k, pixFg, pixSrc))); };

    // --- VSR style: the user's where this card loads it (its files: kCapVsrFamilies; the streaming style: the GPU table's family row), or Auto
    int family = int(VsrStyle::Standard);
    std::wstring styleNote;
    if (enlarge) {
        VsrStyle st = s.vsrStyle;
        const auto loads = [&](VsrStyle v) { return v == VsrStyle::Standard || (g.has(kCapVsrFamilies) && (v != VsrStyle::Streaming || FamilyRow(g.family).vsrStreaming)); };
        if (st == VsrStyle::Auto) {
            // the first of the policy data's upscale.style order this card loads; as shipped the high bitrate style wherever its files are there, at every bitrate; never the streaming style. MEASURED
            // (RTX 5090, 2026-12-02, real excerpts against their originals, in motion): the standard style at level 4
            // flickers on still areas (held anime 0.81 RMS codes from frame to frame against 0.09 for a plain resize; high
            // bitrate level 4: 0.23) and the streaming style rings (halos ~3.7x a plain resize's); high bitrate was closer
            // to the original than the standard style on 37 of 45 inputs, the compressed web-stream ones included
            st = VsrStyle::Standard;
            for (const auto& [v, e] : AutoOrder<VsrStyle>(ord.types, ord.policy, "upscale.style", settings::kWords_vsrStyle, facts)) if (loads(v)) { st = v; break; }
            if (st != VsrStyle::Standard) styleNote = st == VsrStyle::HighBitrate ? L", high bitrate style" : Tx::F(L", {} style", VsrStyleLabel(st));
        } else if (!loads(st)) {
            styleNote = L", standard style (" + (g.has(kCapVsrFamilies) ? L"this card does not load the streaming style" : g.reason[kCapVsrFamilies]) + L")"; st = VsrStyle::Standard;
        } else if (st != VsrStyle::Standard) styleNote = Tx::F(L", {} style", VsrStyleLabel(st));
        family = int(st);
    }

    // --- deband (PushMPC's pass on the source; 8-bit SDR only)
    const bool debandEligible = !src.hdr && !src.tenBit;
    const bool debandLight = src.bppEq >= policy::NumberOf(ord.policy, policy::Num::DebandAnimeLow);
    bool deband = false;
    if (s.deband == kOff) r.debandNote = L"off";
    else if (!debandEligible) r.debandNote = src.hdr ? L"off, HDR source (banding is rare there)" : L"off, 10-bit source (banding is rare there)";
    else if (s.deband != kAuto) { deband = true; r.debandNote = L"on"; }
    else if (policy::AutoOn(ord.policy, "deband", facts)) {   // the preset's autoOn: as shipped drawn by hand at any bitrate, else up to highBitrate
        // anime round 5: flat cel fills band in any 8-bit encode, so animation gets the pass whatever the bitrate, with
        // the anime preset (wider radius, less grain; grain seeded per drawing in pushcore); Blu-ray class keeps Low
        deband = true;
        r.debandNote = !hand ? (src.bppEq < 0 ? L"on, 8-bit source" : Tx::F(L"on, 8-bit source at {:.2f} bits per pixel", src.bppEq)) : debandLight ? Tx::F(L"on, animation (flat fills band), Low at {:.2f} bits per pixel", src.bppEq) : L"on, animation (flat fills band): anime preset";
    }
    else r.debandNote = L"off, " + rateNote;
    r.debandStrength = int(s.debandStrength);
    if (deband && s.deband == kAuto && hand) r.debandStrength = int(debandLight ? DebandStrength::Low : DebandStrength::Anime);
    r.grainRemoval = GrainRemovalFor(s, ord.policy, facts);
    r.grainStrength = s.grainStrength;
    r.grainNote = s.grainRemoval == kOff ? L"off" : s.grainRemoval != kAuto ? L"on (pinned)" : r.grainRemoval ? L"Auto: on while grain is measured" : L"Auto: off until its checks on clean film are done";
    if (r.grainRemoval && src.atOnce) { r.grainRemoval = 0; r.grainKept = true; r.grainNote = L"off, this player shows every picture at once"; }

    // --- Neural Rendering (DLSS 5 NR, the AMD ports): only when the user turns it on (and this GPU has an NR runtime).
    // The general Auto never turns it on: it changes the look of the picture and is very heavy; a legacy Auto (kAuto) is
    // Off. Neural Rendering's own drop-down: Custom (kNrCustom) runs it with its own look. Its own Auto (kNrAuto) runs the
    // user's preset (NrAutoPick: the measured content class only, never the Animation setting or file names); pushcore gets
    // the preset's dials (r.nrAuto / r.nrDials -> core_fill.h NrFillCore, autopick.h ToCore)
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
            r.cleanNote = !a.on ? Tx::F(L"off, {}: {}", NrPresetStr(s.nrPreset), a.why)
                        : g.nrDials ? Tx::F(L"on, {} ({})", NrPresetStr(s.nrPreset), a.why)
                        : Tx::F(L"on, engine default look (this engine cannot take preset settings; {})", a.why);
        }
    }
    else if (s.cleanUp != kNrCustom) { r.cleanNote = L"off"; }
    else if (!g.has(kCapNr)) { r.cleanNote = L"off, " + g.reason[kCapNr]; }
    else { nr = true; r.cleanNote = L"on"; }
    // a limit of the preset on NR (the user's own choice, so one that holds pins): the FG plan never counts it (B2M finding 1)
    if (const policy::Held h = policy::held(ord.types, ord.policy, "nr.on", facts, true); nr && h.tier) { nr = false; r.nrAuto = false; r.cleanNote = L"off (" + HeldWhy(h) + L")"; }
    r.nr = nr;
    // W4a (orchestrator's call, no new local measurement): the prior is the 1080p work size. Until this PC has measured NR
    // (learnedNr), an Auto preset that runs at its own size on a core that takes the dials counts the prior scaled up with the
    // NR work size (W4f: NrSizeScale, 3x at 4K; W4a's was the pixel ratio), never below the prior: so the first plan does not
    // over-commit frame generation and step down later. Custom and an older core's default look keep the prior (their conditions match it). Temporal is not modelled.
    // W4c: the NR work size and temporal flag this plan runs (an Auto preset on a dials core: its size / temporal; Custom and an
    // older core: the engine default, Realtime, temporal off). A learned cost (any size / flag, NrPlanMs) replaces the prior; with
    // none, the prior x NrSizeScale (W4f: 3x at 4K, was W4a's pixel ratio 4x), never below it (Realtime never exceeds 1080p:
    // x1 as before). W4f: NR works on the SR output (SR -> NR), so the work size comes from the enlarged size when this plan
    // enlarges (enlarge), else from the source.
    const bool nrDialsRun = nr && r.nrAuto && r.nrCoreDials;
    auto nrWorkMpxAt = [&](int size) { return NrWorkMpx(out.w, out.h, size); };
    // NRS5 (interim, decision memo NRS1 section 4): a learned cost never plans below the prior x the size scale. The learned NR
    // (the NR stage's own timing) under-read the graph's NR by 19-26 % (NRS2 / NRS4: 4K native learned 1.034 ms per Mpx = 8.6 ms
    // vs the harness's 60p graph p95 11.6 ms on the same clip), so a 4K 59.94p plan opened frame generation beside NR and stepped
    // it down at run time. The floor is the card's first figure (nrPriorMs), not a learned 1080p NrMs (which also sits in c.nrMs).
    // RTX 50 at 4K: 4.0 x 3.0 = 12.0 ms (>= the 11.6 ms measured). Until LearnCosts counts NR from the graph span.
    // NRS6: the floor only where the prior is measured (RTX 50); elsewhere the learned value x kNrLearnedUnderRead.
    const std::vector<policy::Level> noSizes; const policy::Type* nrType = ord.types.find("nr.size"); const std::vector<policy::Level>& sizes = nrType ? nrType->impls.front().levels : noSizes;
    const auto nrStepAt = [&](int size, double above) {
        const double mpx = nrWorkMpxAt(size);
        std::string word; for (const policy::Level& l : sizes) if (word.empty() && nrWorkMpxAt(NrSizeParse(l.native)) <= mpx + 1e-9) word = l.id;   // the data's level of this size, or the next smaller one
        const double nrFloorMs = c.nrPriorMs * NrSizeScale(mpx);
        if (double learnedNrMs = 0; NrPlanMs(c, mpx, nrDialsRun && r.nrDials.temporal, learnedNrMs))
            return NrStep{ size, word, c.nrMeasured ? std::max(learnedNrMs, nrFloorMs) : learnedNrMs * kNrLearnedUnderRead, above > 0 && mpx > above + 1e-9, true };
        return NrStep{ size, word, c.nrMs * NrSizeScale(mpx), above > 0 && mpx > above + 1e-9, c.nrMeasured };
    };
    std::vector<NrStep> nrSteps;   // the sizes the search may choose from, largest first
    const int nrSize = nrDialsRun ? r.nrDials.size : kNrSizeRealtime;
    if (nr) nrSteps.push_back(nrStepAt(nrSize, 0));
    // NRS7 (the user, 12-07): NR priority Performance's size rung : the preset's size, then each smaller step (by work
    // Mpx). The measured-cost re-plan runs this same code, so over budget at run time lowers NR's size instead of the
    // multiplier. NR priority Visuals, Custom and an older core never move the size.
    if (nrDialsRun && s.nrPriority == NrPriority::Performance) {
        // S11 walk rule (LadderHolds): at the half the running size is held (both ways); S10: a cost code that reaches nr.size's tier t
        // caps the top step at the data's level t. S11: the steps are the data's levels (NrSizeParse; unreadable = parse error)
        const bool nrHeld = LadderHolds(ord, run, "nr.size");
        std::vector<int> steps; for (const policy::Level& l : sizes) steps.push_back(NrSizeParse(l.native));
        if (nrHeld && run.nrRunningSize >= 0) r.nrDials.size = run.nrRunningSize;
        if (const int t = CostTier(ord, "nr.size", run.ladderUpCap); t > 0 && nrWorkMpxAt(steps[size_t(t)]) < nrWorkMpxAt(r.nrDials.size) - 1e-9) r.nrDials.size = steps[size_t(t)];
        const double presetMpx = nrWorkMpxAt(r.nrDials.size), runMpx = run.nrRunningSize >= 0 ? nrWorkMpxAt(run.nrRunningSize) : 0.0;
        nrSteps = { nrStepAt(r.nrDials.size, runMpx) };
        for (int z : steps) if (!nrHeld && nrWorkMpxAt(z) < nrWorkMpxAt(nrSteps.back().size) - 1e-9 && nrWorkMpxAt(z) <= presetMpx) nrSteps.push_back(nrStepAt(z, runMpx));
    }

    // ------------------------------------------------------------------------------------ what there is to choose from
    WayList o; pick::Ask& ask = o.ask;
    ask.preset = &ord; ask.quality = &quality::Current(); ask.facts = facts; ask.film = CaseOf(ord.policy, src, r.animation, r.drawnCg, out.h); ask.fps = fps; ask.screen = { d.refreshHz, d.vrr };
    ask.sizes = { { src.w, src.h }, out }; ask.brief = true;
    if (nrDialsRun && s.nrPriority == NrPriority::Performance) ask.yields = { "nr.size" };   // the user's word: its size gives way first
    for (const char* type : { "fg.method", "upscale.method" }) if (std::vector<std::string> own = OwnOrder(ord, type, facts); !own.empty()) ask.order[type] = std::move(own);
    const int code = run.ladderUpCap; const bool autoFrames = s.smoother == kAuto;
    const FgMethod runs = FgMethod(run.fgRunningMethod);
    // this question is about the frames that run now
    bool keeps = as && as->multiplier >= 2 && as->fgMethod == runs && as->fgQuality == run.fgRunningQ && as->multiplier <= run.fgRunningMult;
    const auto off = [&](costs::Id id) { return c.off[size_t(id)]; };

    // --- the upscalers (RTX VSR: a way per level). The anime models: on animation only, where the picture is enlarged (2x / 4x models); Auto takes them where the driver's Video
    // Super Resolution is not available, and before it above DVD size (content_detect.h); asked for (Upscaler Anime) on any content, from the first frame
    const bool animeAsked = s.upscaler == Upscaler::Anime;
    if (enlarge && g.has(kCapAnimeSr) && src.h <= kFullHdH && (animeAsked || (s.upscaler == Upscaler::Auto && r.animation && r.policy.animeUpscaler && CostTier(ord, "upscale.anime", code) == 0
        && pushmpc::content::AutoAnimeSrBesideVsr(g.has(kCapRtxVsr) || g.has(kCapIvsr), src.h) && pushmpc::content::AutoAnimeSrTakesTransfer(pushmpc::content::AnimeSrFeed::PushcoreProxy, src.hdr ? 16 : 1)))) {
        const int own = animeAsked ? AnimeSrModelIndex(s.animeModel) : -1;
        std::map<std::string, std::string> block{ { "upscale.anime", "on" } };   // a user's order that names another one first takes them out of their block
        if (const auto at = ask.order.find("upscale.method"); at != ask.order.end() && at->second.front() != "push.anime") block.clear();
        for (const int m : own >= 0 ? std::vector<int>{ own } : AnimeSrRanksOf(ord.policy, src.h).models) {
            // the _DS (denoise + sharpen) variants only where the policy allows them (hand-drawn): on rendered CG they are further from the master than the default scaler (measured)
            const int ds = own < 0 && lowBitrate && r.policy.animeUpscalerDs ? AnimeSrDsOf(m) : -1, use = ds >= 0 ? ds : m;
            Meant way; way.up = Upscaler::Anime; way.level = 1; way.model = use;
            way.ms = [f = PriceOf(AnimeSrCostMs(use, src.w, src.h, out.w, out.h, c.card, c.animeSrLearned[use]), off(costs::Id::AnimeSr), c.animeSrLearned[use] >= 0)](int) { return f; };
            o.add({ "upscale.method", "push.anime", stored::Bytes(std::wstring(AnimeSrModel(m).id)), 1, block }, std::move(way));
        }
        r.animeOffered = !o.means.empty();
    }
    const Upscaler instead = animeAsked ? UpscalerThatRuns(g, Upscaler::Auto) : usual;   // Anime, where no model suits the picture
    if (enlarge && !(animeAsked && r.animeOffered)) for (const UpRow& u : kUpRows) {
        if (u.v == Upscaler::Auto || u.v == Upscaler::Anime || (u.v == Upscaler::Xess && u.v != instead && !FamilyRow(g.family).xess) || (u.v != instead && (s.upscaler != Upscaler::Auto || !g.has(u.cap)))) continue;
        const bool rtx = u.v == Upscaler::Rtx; if (!rtx && s.upscaler == Upscaler::Auto && s.sharper != kAuto && g.has(kCapRtxVsr)) continue;   // a level the user picked is RTX VSR's
        const std::string provider = ProviderOf(ord.types, "upscale.method", int(u.v), settings::kWords_upscaler);
        const SrWayPick path = srStage || !core ? PickSrWay(u, { s.twoSteps == 1, s.supersampling == 1, s.smartSr == 1 && rtx, SrOutside(u.v, g.nvidia(), g.family), g.srWaysLost }, { src.w, src.h }, out) : SrWayPick{};
        const int top = !rtx ? 1 : s.sharper != kAuto ? std::min(s.sharper, levelMost) : policy::LevelAt(ord.types, "upscale.level", CostTier(ord, "upscale.level", code));   // P676: the ladder's cap, on Auto's level only
        for (int l = rtx && s.sharper == kAuto ? 1 : top; l <= top; ++l) {
            Meant way; way.up = u.v; way.level = l; way.path = path.way; std::map<std::string, std::string> level; if (rtx && s.sharper == kAuto) level["upscale.level"] = std::to_string(l);
            way.ms = [f = PriceOf(SrCost(c, path.way, Pix(path.via.w, path.via.h), l, false, pixFg, family, u.v, 0), off(u.first), u.learned && c.*u.learned)](int) { return f; };
            pick::Way one{ "upscale.method", provider, rtx ? std::to_string(l) : "", 1, std::move(level) }; if (rtx) one.style = ProviderOf(ord.types, "upscale.style", family, settings::kWords_vsrStyle);
            o.add(std::move(one), std::move(way));
        }
    }

    // --- frame generation: a way per method and quality
    std::wstring notes; std::vector<FgRow> rows; bool pinnedMethod = false;
    const bool held = LadderHolds(ord, run, "fg.method") && runs != FgMethod::Auto && s.fgMethod == FgMethod::Auto;   // S11 walk rule: the half keeps the running method and quality
    o.add({ "fg.method" }, { [](int) { return pick::Ms{}; } });
    if (s.smoother != kOff && (!as || as->multiplier >= 2)) {
        for (const policy::Impl& i : ord.types.find("fg.method")->impls) if (auto row = RowOf(i, g, s.fgQuality); row && (row->engine || row->stored != FgMethod::Auto) && (as ? row->provider == as->fgProvider : !held || row->stored == runs)) rows.push_back(std::move(*row));
        if (s.fgMethod != FgMethod::Auto) {   // the user's pick is his in both passes
            const FgRow pin = FgRowOf(ord.types, s.fgMethod, g, s.fgQuality);
            if (pinnedMethod = pin.available && (!as || pin.provider == as->fgProvider); pinnedMethod) rows = { pin }; else if (!as) notes = Tx::F(L"{} not available ({}); ", FgMethodLabel(s.fgMethod, g), pin.reason);
        }
    }
    const auto offer = [&](const FgRow& row, const std::map<std::string, std::string>& sets = {}) {
        int most = row.max;
        if (autoFrames) for (const int cap : { row.autoMax, s.autoCap }) if (cap > 0) most = std::min(most, cap);
        std::vector<int> qs; const double spareHigh = HoldSpareMs(ord, "fg.quality", 0);   // a16 #10: a number in the preset's fg.quality hold
        for (const int q : { row.tiers.base, row.tiers.upgrade, row.tiers.fallback }) if (q >= 0 && std::find(qs.begin(), qs.end(), q) == qs.end() && (!as || q == as->fgQuality) && !(held && s.fgQuality == FgQuality::Auto && q != run.fgRunningQ && (run.fgRunningQ == row.tiers.base || run.fgRunningQ == row.tiers.upgrade || run.fgRunningQ == row.tiers.fallback))) qs.push_back(q);
        if (most >= 2) for (const int q : qs) {
            Meant way; way.fg = row; way.q = q;
            way.ms = [&, m = row.stored, engine = row.engine, cost = row.cost, least = row.least, q, room = q == row.tiers.upgrade ? spareHigh : 0.0](int k) {
                if (engine) return k < least ? pick::Ms{ -1 } : EngineMs(cost, k);
                pick::Ms x = PriceOf(FgCost(c, m, q, k, pixFg), off(FgIdOf(c, m, q)), FgMeasured(c, m, q)); x.room = keeps ? 0.0 : room; return x; };
            o.add({ "fg.method", row.provider, row.engine ? row.candidate > 0 ? "way " + std::to_string(row.candidate) : "" : FgLevelWord(row.stored, q, g), most, sets }, std::move(way));   // a level of its own: ways are told apart by it
        }
    };
    const policy::RankRow* ranks = CandidateRanks(ord.policy);
    for (FgRow& row : rows) if (row.available) {
        row.cost = row.cost.On(pixFg);
        if (!row.from || row.from->empty()) { offer(row); continue; }
        // each way of the engine's own is one of the search's: its class' rank tells them apart where the frames are the same, and its share says how many Auto takes
        for (size_t i = 0; i < row.from->size(); ++i) if (const policy::RankClass* e = CandidateClass(ranks, (*row.from)[i]); e && (*row.from)[i].available) {
            FgRow way = row; way.cost = (*row.from)[i].cost.On(pixFg); way.candidate = int(i); way.least = std::max(2, e->minK);
            const int most = MostWithin(way.cost, row.max, std::min(ranks->share, policy::NumberOf(ord.policy, policy::Num::Share)) * 1000.0 / fps);
            way.autoMax = row.autoMax > 0 ? std::min(row.autoMax, most) : most;
            offer(way, { { "fg.candidate", std::to_string(e->rank) } });
        }
    }
    // a provider the user's own order leaves out is not taken, nor a way that runs only by hand (quality.json byHand) where the user did not pick it: the method, and its level where it has some
    const auto userTook = [&](const pick::Way& w, bool level) { const bool fg = w.feature == "fg.method"; return (fg ? pinnedMethod : s.upscaler != Upscaler::Auto) && (!level || w.level.empty() || (fg ? s.fgQuality != FgQuality::Auto : s.sharper != kAuto)); };
    const auto onlyByHand = [&](const pick::Way& w) { return !userTook(w, true) && quality::ByHand(*ask.quality, w.method, w.level, ask.film); };
    for (pick::Way& w : ask.ways) if (!w.method.empty()) {
        if (const auto own = ask.order.find(w.feature); own != ask.order.end() && !userTook(w, false) && std::find(own->second.begin(), own->second.end(), w.method) == own->second.end()) w.why = "the preset leaves it out";
        else if (onlyByHand(w)) w.why = "only by hand";
    }
    // a file of several rates: the counts that are whole for each of them (part B), as high as the graph that runs may vary its count
    const auto built = [&](const FgRow& row, int k, bool ivsr) { const int u = BuiltMult(fps * k, src.cad, src.nCad, g.core.Max()); return u > k && u > LiveMax(row.liveMax, g, ivsr, s.autoCap) ? 0 : u; };
    if (src.nCad) ask.whole = [&](const pick::Way& w, int k) { return built(o.of(w).fg, k, enlarge && usual == Upscaler::IntelVsr) > 0; };

    // --- a host's engine that enlarges what it shows, by Auto: as the least the upscaler can do, so the preset's upscale.level says what goes before it, some added pictures or more of them. What
    // upscale.method tells apart is the sort of an upscaler, a learned one from a filter: these are filters, and no enlarging is none of either
    // What is done with every picture that is shown, whoever chose it: one list and one sum of it, which each of them, grain removal and every refresh ask what is left. A further such step is a row here.
    // byPreset: Auto's goes where the preset's order says; else only where not even the film's own pictures keep up with it. The user's own never goes, so what Auto chose is judged beside it
    struct EachShown { ShownMs is; bool byPreset = false, runs = false; };
    ShownSteps host; for (const EngineRow& e : g.engineRows) { if (e.each.enlarge.ms > 0) host.enlarge = e.each.enlarge; if (e.each.hdr.ms > 0) host.hdr = e.each.hdr; if (e.each.vision.ms > 0) host.vision = e.each.vision; }
    const ShownMs &larger = host.enlarge, &light = host.hdr, &eyes = host.vision;
    enum { kLarger, kLight, kEyes, kBack }; EachShown each[] = { { larger, true, larger.ms > 0 && !larger.mayGo }, { light, false, light.ms > 0 && !light.mayGo }, { eyes, false, eyes.ms > 0 && !eyes.mayGo }, {} };
    const auto shownMs = [&](int k, int but = -1) { double sum = 0; for (int i = 0; i < int(std::size(each)); ++i) if (each[i].runs && i != but && !each[i].is.processor) sum += each[i].is.ms * std::max(1, k); return sum; };
    const auto stepMs = [&](const ShownMs& m, int k) { return pick::Ms{ m.ms * std::max(1, k), m.off, false, m.processor, m.guess, m.spare * r.budgetMs }; };
    const auto enlarging = [&](int k) { return stepMs(larger, k); };
    if (larger.ms > 0) o.add({ "enlarge", "host", "on", 1, { { "upscale.level", "1" } } }, { enlarging });
    if (larger.ms > 0 && larger.mayGo) o.add({ "enlarge", "", "off" }, { [](int) { return pick::Ms{}; } });

    // --- line-art protection and the sign hold act on generated frames only: they go where with them none fit
    constexpr uint32_t kLineOrSigns = PUSHCORE_HOLD_LINE_ART | PUSHCORE_HOLD_SIGNS;
    const pick::Ms nothing{};
    if (r.holdFlags & kLineOrSigns) {
        // round 12b: no line-art prior when the counted route term measured the line-art compose (RouteCost.lineInCompose)
        const double line = (r.holdFlags & PUSHCORE_HOLD_LINE_ART) && !RouteCountsLineArt(src.route) ? kLineArtMs4k * pixFg * c.card : 0.0, signs = (r.holdFlags & PUSHCORE_HOLD_SIGNS) ? c.signs4k * pixFg * c.card : 0.0;
        o.add({ "lineart.hold", "push.fg", "on", 1, { { "lineart.hold", "on" } } }, { [&, line, signs](int k) { return PriceOf(k > 1 ? signs + line * (k - 1) : 0.0, off(costs::Id::Signs4k), c.learnedSigns); } });
        o.add({ "lineart.hold", "push.fg", "off", 1, { { "lineart.hold", "off" } } }, { [nothing](int) { return nothing; } });
    }
    // --- deband, where Auto would run it
    const double debandMs = deband ? DebandCost(c, r.debandStrength, src.w, src.h) : 0.0;
    const policy::Held debandHeld = policy::held(ord.types, ord.policy, "deband", facts, s.deband != kAuto);
    const bool debandAuto = deband && s.deband == kAuto, debandStep = CostTier(ord, "deband", code) > 0;
    if (debandAuto) {
        if (!debandStep) o.add({ "deband", "push.deband", "on", 1, { { "deband", "on" } } }, { [&, debandMs](int) { return PriceOf(debandMs, off(costs::Id::Deband1080), c.learnedDeband); } });
        o.add({ "deband", "push.deband", "off", 1, { { "deband", "off" } } }, { [nothing](int) { return nothing; } });
    }
    // --- Neural Rendering where the user turned it on: its sizes. Beside frames it needs room the stage's own time does not show (kNrFgMargin4kMs), but for the frames that run
    // already; a size above the running one a little more (kNrSizeUpSpareMs), so a step down does not flip back
    for (const NrStep& step : nrSteps) {
        Meant way; way.size = step.size;
        way.ms = [&, step](int k) { pick::Ms m = PriceOf(step.ms, off(costs::Id::Nr), step.measured); m.room = (k > 1 && (!keeps || step.above) ? kNrFgMargin4kMs * pixFg : 0.0) + (step.above ? kNrSizeUpSpareMs : 0.0); return m; };
        o.add({ "nr.size", "push.nr", step.level, 1, { { "nr.size", step.level } } }, std::move(way));
    }
    // --- the rest: the graph's own work, what the user pinned, the cut guard (always with frames), the held-frame route, the player's work per shown picture
    // the SDR to HDR of the core and of NVIDIA's engine on Linux is in it, once for each of the film's pictures. It goes by the rule below where grain removal the user switched on goes before it; else it stays, and the added pictures make room
    const bool grainByHand = s.grainRemoval != kAuto && c.grainByHand;
    const costs::Id ownId = r.hdrItm ? costs::Id::Itm4k : costs::Id::Hdr4k;
    const ShownMs own{ r.hdr ? (r.hdrItm ? c.itm4k : c.hdr4k * c.card) * pixFg : 0.0, off(ownId), off(ownId) > 1.0 && (r.hdrItm || !c.learnedHdr), false, grainByHand && r.grainRemoval && !c.grain.processor && s.sdrToHdr == kAuto };
    double ownMs = own.mayGo ? 0.0 : own.ms;
    const double coreMs = core ? c.base4k * pixFg * c.card : 0.0, pinnedMs = deband && !debandAuto && !debandHeld.tier ? debandMs : 0.0, cleanMs = clean ? VsrCost(c, std::min(s.sharper, levelMost), true, pixFg, 0, Upscaler::Rtx, 0) : 0.0;
    const auto fixedMs = [&] { return coreMs + ownMs + pinnedMs + cleanMs; };
    // Colour vision assist: over each shown picture, by the core or by the player's own drawing; it is the user's own, so the added pictures make room and Auto never takes it
    const double visionMs = core && (g.stages & settings::kStage_vision) && s.colourVision > 0 ? c.vision4k * pixFg * c.card : 0.0;
    const double routeMs = RouteMeanMs(src.route), guardMs = core ? c.guardScore * c.card : 0.0;
    const auto rest = [&](int k) { return PriceOf(fixedMs() + visionMs * std::max(1, k) + (k > 1 ? guardMs + routeMs : 0.0) + (core ? ShowCost(c, d, hdrToSdr, coreTm(k), k, pixFg, pixSrc) : g.shownMs4k * pixFg * c.card * std::max(1, k)), off(costs::Id::Base4k), c.learnedBase); };
    // --- a host's engine that lays Colour vision assist over its pictures, or shows an ordinary film in HDR: part of the rest as the core's own curve is, so the added pictures make room for it, in every preset; Auto's goes where not even the film's
    // own pictures keep up with it beside all the user's own. The assist is the user's own and stays, whatever it takes: Auto's HDR is judged beside it. A guess says so only where it would be too much at its most favourable too: what is left out by one is never measured
    double aloneMs = 0;
    const auto grainOnMs = [&] { return r.grainRemoval && !c.grain.processor ? GrainCost(c, src.w, src.h) : 0.0; };
    const auto lightUp = [&] {
        const auto alone = [&](int but) { return rest(1).ms + (grainByHand ? grainOnMs() : 0.0) + shownMs(1, but); };
        const auto stays = [&](const ShownMs& m, double besideMs) { return m.ms > 0 && (!m.mayGo || besideMs + (m.guess ? m.ms / m.off : m.ms) + stepMs(m, 1).room <= r.budgetMs); };
        each[kEyes].runs = eyes.ms > 0; aloneMs = alone(kLight); each[kLight].runs = stays(light, aloneMs);
        if (own.mayGo && !(run.hdrRuns < 0 ? !r.grainRemoval || stays(own, aloneMs) : run.hdrRuns > 0)) { r.hdr = r.hdrItm = false; r.hdrNote = Tx::F(L"off, no time beside grain removal, which you switched on: {:.1f} ms a picture, {:.1f} ms are left for it", own.ms, std::max(0.0, r.budgetMs - aloneMs)); }
        else ownMs = own.ms;
        if (each[kLight].runs) o.add({ "hdr", "host", "on", 1 }, { [&](int k) { return stepMs(light, k); } });
        if (each[kEyes].runs) o.add({ "vision", "host", "on", 1 }, { [&](int k) { return stepMs(eyes, k); } });
    };
    if (!grainByHand) lightUp();
    // --- film grain removal: the rest makes room for it, unless what it takes here does not even fit beside no added pictures. What the user switched on goes before what Auto or a default chose: theirs
    // before Auto's HDR, one that a default switched on behind it
    if (r.grainRemoval) {
        const double grainMs = GrainCost(c, src.w, src.h), left = std::max(0.0, r.budgetMs - rest(1).ms - shownMs(1));
        const bool known = Measured(c.grain, src.w, src.h); if (GrainFits(grainMs, Judged(c.grain, src.w, src.h), left)) o.add({ "grain", "push.grain", "on", 1 }, { [&, grainMs, known](int) { return PriceOf(grainMs, off(costs::Id::Grain4k), known, c.grain.processor); } });
        else { r.grainRemoval = 0; r.grainKept = true; r.grainNote = Tx::F(L"off, too slow here: {:.1f} ms a picture, {:.1f} ms are left for it", grainMs, left); }
        // ... and grain put back, once for each shown picture
        if (r.grainRemoval && s.grainRestore) {
            each[kBack].is = { SizedMs(c.grainBack, c.card, out.w, out.h), off(costs::Id::Itm4k), !Measured(c.grainBack, out.w, out.h) }; each[kBack].runs = !c.grainBack.processor;
            o.add({ "grain.back", "push.grain.back", "on", 1 }, { [&](int k) { return PriceOf(each[kBack].is.ms * std::max(1, k), off(costs::Id::Itm4k), Measured(c.grainBack, out.w, out.h), c.grainBack.processor); } });
        }
    }
    if (grainByHand) lightUp();
    ask.cost = [&](const pick::Way& w, int k, const pick::Sizes&) { return w.feature.empty() ? rest(k) : o.means[size_t(&w - ask.ways.data())].ms(k); };
    const auto spare = [&](int k) { return EveryRefresh(d.refreshHz, d.vrr, fps * k) ? kFixedRefreshSpareMs : 0.0; };

    // ------------------------------------------------------------------------------------ the search
    const auto framesOf = [](const pick::Plan& p) { const pick::Way* w = p.of("fg.method"); return w && w->most > 1 ? w : nullptr; };
    const auto pinned = [](int k) { return std::vector<pick::Pin>{ { "fg.method", "", "", k } }; };
    const int wanted = as ? as->multiplier : !autoFrames ? s.smoother : 0;
    if (wanted >= 2) ask.pins = pinned(wanted);
    // what the frames that run may take over the budget: what the learned costs drift from one look to the next, and with the faster model loaded (rung 2) what that one saves
    const auto lent = [&](int k) { return !keeps ? 0.0 : kTierHoldMs + (Rung2Carries(run, runs, run.fgRunningQ, k) ? FgCost(c, runs, run.fgRunningQ, k, pixFg) - FgCost(c, runs, run.fgRunningQ - 1, k, pixFg) : 0.0); };
    if (as) ask.hold = [&](int k) { return std::max(lent(k), as->predictedMs + spare(wanted) - r.budgetMs); };   // the frames of the plan at the ladder's top, with what that plan was allowed
    if (weighed) { *weighed = o.weighed(); return r; }
    if (pinnedMethod) o.frames(false, "the user's pin");
    pick::Pick got = pick::Best(ask);
    std::vector<pick::Way> offered;   // before the pinned method went because it does not fit: a count that is held keeps it
    if (pinnedMethod && autoFrames && !as && !got.plan.fits) { offered = ask.ways; o.frames(false, ""); o.frames(true, "does not fit"); got = pick::Best(ask); }
    if (autoFrames && !as) {
        // what runs keeps its frames (and the size of Neural Rendering beside them) where they miss the budget by no more than that: never for fewer pictures, nor for a plan the preset puts first
        const std::vector<pick::Way> all = ask.ways; const pick::Way* now = framesOf(got.plan);
        const auto running = [&](const pick::Way& w) { const Meant& m = o.of(w); return w.most > 1 && m.fg.stored == runs && m.q == run.fgRunningQ; };
        const pick::Way* size = got.plan.of("nr.size"); const bool smaller = size && run.nrRunningSize >= 0 && nrWorkMpxAt(o.of(*size).size) < nrWorkMpxAt(run.nrRunningSize) - 1e-9;
        const bool fault = std::any_of(all.begin(), all.end(), [&](const pick::Way& w) { return running(w) && ord.policy.avoidVisible && quality::Faulty(*ask.quality, w.method, w.level, ask.film); });
        if (runs != FgMethod::Auto && run.fgRunningMult >= 2 && std::any_of(all.begin(), all.end(), running) && !(now && (fault || (running(*now) && got.plan.frames >= run.fgRunningMult && !smaller)))) {
            for (pick::Way& w : ask.ways) if (w.feature == "fg.method") { if (running(w)) w.most = std::min(w.most, run.fgRunningMult); else w.why = "not what runs"; }
            keeps = true; ask.hold = lent;
            const pick::Pick same = pick::Best(ask); const auto front = [&](const pick::Plan& p) { return std::vector<int>(p.place.begin(), p.place.begin() + std::ptrdiff_t(same.frameBlocks)); };
            keeps = same.plan.fits && same.plan.frames >= got.plan.frames && front(same.plan) >= front(got.plan);
            if (keeps) got = same;
            ask.hold = nullptr; ask.ways = all;
        }
        // the count's floor (the ladder's half, CAD-23; the count a film is watched at, step/count.h): the rest is per-frame cost
        if (run.countFloor >= 2 && got.plan.frames < run.countFloor) {
            if (!offered.empty()) ask.ways = std::move(offered);
            ask.pins = pinned(run.countFloor);
            if (const pick::Pick held = pick::Best(ask); held.plan.frames > got.plan.frames) { got = held; keeps = false; notes += Tx::F(L"{}x stays: what a frame costs gives way first; ", held.plan.frames); }
            ask.pins.clear();
        }
        // a row that renders any timestep (capture): every refresh its own frame where its pairs fit beside the rest
        for (const Meant& m : o.means) if (const int n = int(std::ceil(d.refreshHz / fps)); m.fg.anyPhase && !onlyByHand(ask.ways[size_t(&m - o.means.data())])) {
            const pick::Way* up = got.plan.of("enlarge"); each[kLarger].runs = up && up->level == "on";   // where the counted plan enlarges, this one has to as well
            double sum = rest(1).ms + grainOnMs() + (m.fg.cost.cpu ? 0.0 : m.fg.cost.Pairs(n)); for (const EachShown& e : each) if (e.runs && !e.is.processor) sum += pick::Counts(stepMs(e.is, n), n) + stepMs(e.is, n).room;
            if (m.fg.cost.Pairs(n) > r.budgetMs || sum > r.budgetMs) continue;
            o.frames(true, "every refresh its own frame"); got = pick::Best(ask); ask.ways = all; keeps = false;
            r.everyRefresh = true; r.fgMethod = m.fg.stored; r.fgProvider = m.fg.provider; r.fgQuality = 0; r.fgRowMs = m.fg.cost.Pairs(n); notes = Tx::F(L"every refresh its own frame ({} per source frame)", n);
            break;
        }
    }

    // ------------------------------------------------------------------------------------ the answer in pushcore's words
    const pick::Plan& plan = got.plan; const pick::Way* frames = framesOf(plan);
    const int k = r.multiplier = frames ? plan.frames : 1;
    const auto chosen = [&](const char* feature) { return plan.of(feature); };
    r.predictedMs = rest(k).ms; r.routeMs = k > 1 ? routeMs : 0.0;
    for (const pick::Way& w : plan.ways) if (const Meant& m = o.of(w); &w != frames) r.predictedMs += m.ms(k).ms; else r.predictedMs += m.fg.engine ? m.fg.cost.cpu ? 0.0 : m.fg.cost.At(k) : FgCost(c, m.fg.stored, m.q, k, pixFg);
    if (frames) {
        const Meant& m = o.of(*frames);
        r.fgMethod = m.fg.stored; r.fgProvider = m.fg.provider; r.fgQuality = m.q; if (m.fg.engine) r.fgRowMs = m.fg.cost.At(k), r.fgCandidate = m.fg.candidate;
        r.qualityNote = std::wstring(QualityName(r.fgMethod, r.fgQuality)) + (s.fgQuality == FgQuality::Auto ? L"" : L" (your choice)");
        // P597 (B): kept only because rung 2 carries it: its true plan misses
        if (keeps && Rung2Carries(run, r.fgMethod, r.fgQuality, k) && r.predictedMs + spare(k) > r.budgetMs + kTierHoldMs) {
            r.rung2Carried = true; r.qualityNote += Tx::F(L"; VFG {} per pair on demand (rung 2) instead of a {} graph", QualityName(r.fgMethod, r.fgQuality - 1), QualityName(r.fgMethod, r.fgQuality - 1));
        }
    }
    // what is done with every picture that is shown: does it run, does the film keep up with it, and what is left for it beside all else
    if (const pick::Way* w = chosen("enlarge"); w && !r.everyRefresh) each[kLarger].runs = w->level == "on";
    const int shown = r.everyRefresh ? int(std::ceil(d.refreshHz / fps)) : k; const double takesMs = r.predictedMs + (r.everyRefresh ? r.fgRowMs + shownMs(shown) - shownMs(1) : 0.0);
    const auto answer = [&](int i) { const EachShown& e = each[i]; const bool alone = e.is.mayGo && !e.byPreset;   // alone: it is judged by the film's own picture
        return ShownStep{ e.runs, e.is.mayGo || takesMs <= r.budgetMs, std::max(0.0, alone ? r.budgetMs - aloneMs : (r.budgetMs - takesMs) / shown + (e.runs ? e.is.ms : 0.0)), alone ? 1 : shown }; };
    r.each = { answer(kLarger), answer(kLight), answer(kEyes) }; if (larger.mayGo && light.ms > 0 && !r.each.hdr.on) r.each.enlarge.fits = false;   // Auto's enlarging goes before HDR does
    if (const pick::Way* w = chosen("lineart.hold"); w && w->level == "off") {
        r.animModeNote += Tx::F(L"; {} off (with them no frame generation would fit)", (r.holdFlags & kLineOrSigns) == kLineOrSigns ? L"line art and sign hold" : (r.holdFlags & PUSHCORE_HOLD_LINE_ART) ? L"line art" : L"sign hold");
        r.holdFlags &= ~kLineOrSigns;
    }
    if (deband && debandHeld.tier) { deband = false; r.debandNote = L"off (" + HeldWhy(debandHeld) + L")"; }
    else if (const pick::Way* w = chosen("deband"); w && w->level == "off") { deband = false; r.debandNote = debandStep ? L"off for now, to keep the frame rate" : L"off, its time goes to what the preset puts first"; }
    r.deband = deband;
    if (const pick::Way* w = chosen("nr.size")) for (const NrStep& step : nrSteps) if (step.size == o.of(*w).size) {
        r.nrCountedMs = step.ms; r.nrDials.size = step.size;
        if (step.size != nrSteps.front().size) r.cleanNote += Tx::F(L"; work size {} to keep frame generation at {}x (NR priority: performance)", NrSizeLabel(step.size), k);
    }

    // --- the upscaler
    const pick::Way* up = chosen("upscale.method"); const Meant way = up ? o.of(*up) : Meant{};
    r.sr = up || clean; r.artifactReduction = clean; r.srMethod = up ? way.up : instead;
    r.srLevel = up ? way.level : clean ? std::min(s.sharper, levelMost) : 0; r.srFamily = up && way.up == Upscaler::Rtx ? family : int(VsrStyle::Standard);
    r.srWay = way.path; r.animeModel = way.model; r.outW = out.w; r.outH = out.h;
    const std::wstring heldNote = levelHeld.tier && r.srLevel == levelMost ? L" (" + HeldWhy(levelHeld) + L")" : L"";
    if (up) r.sharperNote = way.up == Upscaler::Rtx ? Tx::F(L"level {}{}, to {}x{}{}", r.srLevel, heldNote, out.w, out.h, styleNote) : Tx::F(L"{} to {}x{}", UpscalerName(way.up, 0, way.model), out.w, out.h);
    else if (clean) r.sharperNote = Tx::F(L"artifact reduction level {}{}", r.srLevel, heldNote);
    else if (s.sharper != kAuto) r.sharperNote = s.sharper == kOff ? L"off" : L"off, artifact reduction needs RTX VSR";
    else if (scale > kEnlargeFrom) r.sharperNote = Tx::F(L"off, the video already fills the {}x{} screen", d.width, d.height);
    // artifact reduction of a low-bitrate picture already at the output size measured no closer to the original
    // than the picture as it is (-0.44 to +0.12 dB, RTX 5090, 2026-12-02): Auto leaves it off; the user's level applies
    else r.sharperNote = Tx::F(L"off, the video is already {}x{} ({}{})", src.w, src.h, rateNote, lowBitrate && r.srMethod == Upscaler::Rtx ? L"; artifact reduction measured no closer to the original" : L"");
    if (s.upscaler != Upscaler::Auto && !g.has(picked.cap) && r.srMethod != s.upscaler) r.sharperNote += Tx::F(L" ({}: {})", picked.name, g.reason[picked.cap]);
    if (ChooseSharpness(s, r)) r.sharperNote += L", without sharpening";
    if (r.animeModel >= 0) r.animeSrNote = Tx::F(L"{}{} ({:.1f} ms a frame)", animeAsked ? L"pinned: " : L"", AnimeSrModel(r.animeModel).label, way.ms(k).ms);
    else if (animeAsked) r.animeSrNote = !g.has(kCapAnimeSr) ? L"pinned, not available" : src.h > kFullHdH ? L"pinned, not used: the source is above 1080 lines" : L"pinned, not used: the picture is not enlarged";
    else if (r.animeOffered) r.animeSrNote = Tx::F(L"not used: {} with {}x stands before it in {}", UpRowOf(r.srMethod).name, k, stored::Wide(ord.policy.name));
    else if (r.animation && enlarge && g.has(kCapAnimeSr) && src.h <= kFullHdH) r.animeSrNote = s.upscaler != Upscaler::Auto ? Tx::F(L"candidate (Upscaling engine pinned to {})", UpRowOf(s.upscaler).name)
        : pushmpc::content::AutoAnimeSrBesideVsr(g.has(kCapRtxVsr) || g.has(kCapIvsr), src.h) ? std::wstring(L"candidate") : Tx::F(L"candidate (DVD size and below: {} stands first)", UpRowOf(r.srMethod).name);

    // --- why no more frames: in words and as numbers (a host words them itself)
    const policy::Held mostHeld = policy::held(ord.types, ord.policy, "fg.multiplier", facts, !autoFrames);
    const int most = mostHeld.tier ? policy::LevelAt(ord.types, "fg.multiplier", mostHeld.tier) : 0;
    const pick::Way* next = frames;   // none: the cheapest one there is
    if (!frames) for (const pick::Way& w : ask.ways) if (w.most > 1 && (!next || o.of(w).ms(2).ms < o.of(*next).ms(2).ms)) next = &w;
    const bool stays = autoFrames && run.countHeld && k == s.autoCap;   // the film plays on: no other count was asked for
    if (as) { r.stoppedAt = as->stoppedAt; r.fgSearch = as->fgSearch; }
    else if (s.smoother == kOff) r.stoppedAt = L"off";
    else if (r.everyRefresh) r.stoppedAt = notes;
    else if (stays && k == 1) r.stoppedAt = L"1x stays while the film plays without a break";
    else if (!next) r.stoppedAt = notes.empty() ? L"no frame generation method on this GPU" : notes;
    else {
        const Meant& m = o.of(*next); const std::wstring label = FgMethodLabel(m.fg.stored, g); std::wstring why;
        struct Takes { double ms = 0, processorMs = 0, room = 0; bool guess = false; };
        const auto takes = [&](int n) { Takes t;   // the same plan with n pictures, as the search counts it
            const auto more = [&](const pick::Ms& x) { if (x.ms < 0) return; (x.processor ? t.processorMs : t.ms) += pick::Counts(x, n); t.room += x.room; t.guess = t.guess || (x.guess && n > pick::kSureFrames); };
            more(rest(n)); more(m.ms(n)); for (const pick::Way& w : plan.ways) if (w.feature != "fg.method") more(o.of(w).ms(n));
            return t; };
        const auto room = [&](int n) { return r.budgetMs + lent(n); }; const int makes = most >= 2 ? std::min(next->most, most) : next->most;
        FgSearch at;
        for (int n = 2; n <= makes && !at.stopAt; ++n) {
            const Takes t = takes(n); at.overRefresh = fps * n > d.refreshHz * kRefreshSlack;
            if (!at.overRefresh && t.ms + t.room + spare(n) <= room(n) && (!m.fg.cost.cpu || t.processorMs + spare(n) <= r.budgetMs)) at.lastFit = n; else at.stopAt = n;
        }
        if (!autoFrames) why = wanted > k ? k == m.fg.max ? MostOf(label, k, wanted) : std::to_wstring(k) + L"x: " + HeldWhy(mostHeld) : std::wstring(L"fixed");
        else if (at.overRefresh) why = Tx::F(L"refresh {:.2f} Hz ({}x would be {:.1f} fps)", d.refreshHz, at.stopAt, fps * at.stopAt);
        else if (const int n = at.stopAt) {
            const Takes t = takes(n);
            why = Tx::F(L"GPU budget ({} {}x would take {:.1f} of {:.1f} ms{}{}{})", label, n, t.ms, r.budgetMs, t.guess ? L", a first estimate" : L"", routeMs > 0 ? Tx::F(L", {:.1f} ms of it the held-frame route", routeMs) : std::wstring(),
                        t.ms > room(n) ? std::wstring() : t.ms + spare(n) > room(n) ? Tx::F(L"; a new frame on every refresh of a fixed {:.2f} Hz needs {:.0f} ms spare", d.refreshHz, spare(n)) : Tx::F(L"; frame generation beside NR needs {:.1f} ms spare", t.room));
        }
        else why = makes == most ? Tx::F(L"{}x: {}", makes, HeldWhy(mostHeld)) : stays && makes == k ? Tx::F(L"{}x stays while the film plays without a break", k) : autoFrames && makes == s.autoCap ? Tx::F(L"{}x: Auto's cap after late frames in this file (delivery check or FG ladder hold)", makes)
                 : makes < m.fg.max ? Tx::F(L"{}x, the most Auto takes from {} here", makes, label) : MostOf(label, makes);
        if (autoFrames && k > 1 && !d.vrr && !CadenceEven(d.refreshHz, fps * k)) why = Tx::F(L"{}x is uneven at {:.2f} Hz but holds shortest ({:.1f} ms); next: {}", k, d.refreshHz, HoldMs(d.refreshHz, d.vrr, fps * k), why);
        else if (autoFrames && at.lastFit > k) why = HoldMs(d.refreshHz, d.vrr, fps * at.lastFit) < HoldMs(d.refreshHz, d.vrr, fps * k) - kSameHoldMs ? Tx::F(L"{}x would fit, the preset puts something else first; next: {}", at.lastFit, why)
            : Tx::F(L"cadence at {:.2f} Hz ({}x would not show frames shorter); next: {}", d.refreshHz, at.lastFit, why);
        // CAD-4c: part B only where the method that runs varies its count live, beside the upscaler that runs
        if (autoFrames && src.nCad && k > 1) { const int b = built(m.fg, k, way.up == Upscaler::IntelVsr); if (b > k) r.built = b; if (!b) why = L"part A, no whole count for every seen cadence; " + why; }
        r.stoppedAt = notes + why; r.fgSearch = at;
    }
    if (most && !mostHeld.note.empty()) r.stoppedAt = stored::Wide(mostHeld.note);
    r.smootherNote = k >= 2 ? Tx::F(L"{} {}x, {:.1f} fps{}", FgMethodLabel(r.fgMethod, g), k, fps * k, r.qualityNote.empty() ? std::wstring() : L", " + r.qualityNote) : (s.smoother == kOff ? L"off" : L"off, " + r.stoppedAt);
    r.fgNote = k >= 2 ? Tx::F(L"{} ({})", FgMethodLabel(r.fgMethod, g), QualityName(r.fgMethod, r.fgQuality)) : L"off";
    if (d.battery && s.onBattery == BatteryMode::Light) r.batteryNote = L"on battery: light profile";
    // --- HDR to SDR: decided for the multiplier in use (the filter applies it when the player connects)
    r.coreToneMap = coreTm(k);
    if (!src.hdr) r.toneMapNote = L"";
    else if (d.hdr) r.toneMapNote = L"none, Windows HDR is on (HDR10 to the renderer)";
    else if (s.hdrToSdr != HdrToSdr::Auto) r.toneMapNote = r.coreToneMap ? L"PushMPC (your choice)" : L"the renderer (your choice)";
    else {
        const double own = c.coreTm4k * pixSrc * c.card, rend = c.rendererTm4k * pixFg * k * c.card;
        r.toneMapNote = r.coreToneMap ? Tx::F(L"PushMPC, {:.2f} ms per source frame (the renderer: {:.2f} ms for {} shown frames)", own, rend, k)
                                      : Tx::F(L"the renderer, {:.2f} ms for {} shown frames (PushMPC: {:.2f} ms)", rend, k, own);
    }
    return r;
}

// The plan's intake, the one check of every method index that enters the plan: an FG method, asked or running, outside the method table kFgFacts
// (a store typed by hand: VFG-EMA = -1, the pmml engines' pin; a newer host's number) plans as Auto (running: none), named in the plan's note.
// The upscaler needs none: kUpRows is searched with a fallback row (UpRowOf), and Off pins the usual one
struct PlanIn { Settings s; Running run; std::wstring note; };
template <class Tx> inline PlanIn PlanIntake(const Settings& s, const Running& run)
{
    PlanIn in{ s, run, {} };
    const auto known = [](int m) { return m >= 0 && size_t(m) < std::size(kFgFacts); };
    if (!known(int(s.fgMethod))) { in.note = Tx::F(L"Frame generation engine {} not known: Auto; ", int(s.fgMethod)); in.s.fgMethod = FgMethod::Auto; }
    if (!known(run.fgRunningMethod)) { in.note += Tx::F(L"running frame generation engine {} not known: none; ", run.fgRunningMethod); in.run.fgRunningMethod = 0; }
    return in;
}
// Auto's plan, for every host. ord: the policy it reads. At a code of the cost ladder: the frames of the plan at its top, and beside them what that code leaves
template <class Tx = PlanText> inline Choice Decide(const LadderOrder& ord, const Settings& asked, const Source& src, const Display& d, const Costs& costsIn, const Gpu& g = {}, const Running& ran = {})
{
    const PlanIn in = PlanIntake<Tx>(asked, ran);
    const auto plan = [&](const Settings& s) {
        if (in.run.ladderUpCap <= 0) return PlanWith<Tx>(ord, s, src, d, costsIn, g, in.run);
        Running top = in.run; top.ladderUpCap = 0;
        const Choice at = PlanWith<Tx>(ord, s, src, d, costsIn, g, top);
        return PlanWith<Tx>(ord, s, src, d, costsIn, g, in.run, &at);
    };
    Choice c = plan(in.s);
    c.smootherNote = in.note + c.smootherNote;
    if (c.srWay == SrWay::Once) return c;
    Settings once = in.s; once.twoSteps = once.supersampling = kAuto;   // what the option costs: the same plan without it
    const Choice o = plan(once);
    if (o.multiplier > c.multiplier) c.sharperNote += Tx::F(L"; {}: {}x instead of {}x", SrWayName(c.srWay), c.multiplier, o.multiplier);
    else if (o.srLevel > c.srLevel) c.sharperNote += Tx::F(L"; {}: level {} instead of {}", SrWayName(c.srWay), c.srLevel, o.srLevel);
    return c;
}
// the methods Auto weighs for this film on this PC
template <class Tx> inline std::vector<Weighed> WeighedFor(const Settings& s, const Source& src, const Display& d, const Costs& c, const Gpu& g)
{
    std::vector<Weighed> all; PlanWith<Tx>(policy::OrderOf(s.preset), s, src, d, c, g, Running{}, nullptr, &all); return all;
}
// S11: the user's preset's built-in policy (the one enum lookup; DR-P1's policy handle replaces it)
template <class Tx = PlanText> inline Choice Decide(const Settings& s, const Source& src, const Display& d, const Costs& costsIn, const Gpu& g = {}, const Running& run = {})
{
    return Decide<Tx>(policy::OrderOf(s.preset), s, src, d, costsIn, g, run);
}
// Whether Auto's plan for a drawn picture takes the anime upscaler (the VLC bridge's pm_pc_anime_step): the plan's own word and no rule beside it. arms: it does, or it was not
// for the plan to say (no model at this size, DVD size, HDR, a pinned upscaler: the caller's own rules). Else what the plan runs instead (own) and what it would leave with the
// anime upscaler (with), for the words (decide_text.h AnimeStepText)
struct AnimeStep { bool arms = true; Choice own, with; };
template <class Tx = PlanText> inline AnimeStep AnimeStepKept(const Settings& s, const Source& drawn, const Display& d, const Costs& c, const Gpu& g)
{
    AnimeStep a; a.own = Decide<Tx>(s, drawn, d, c, g);
    if (a.arms = !a.own.animeOffered || a.own.srMethod == Upscaler::Anime; a.arms) return a;
    Settings with = s; with.upscaler = Upscaler::Anime; a.with = Decide<Tx>(with, drawn, d, c, g);
    return a;
}

} // namespace pm
