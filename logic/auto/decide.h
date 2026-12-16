// logic/auto/decide.h - PushMPC "Auto": the upgrade ladder. Pure: no OS call, GPU or clock; the host passes every fact in.
//
//  1. Frame generation first. The method in the policy data's fg.method order for this GPU (schema/auto/types.json
//     "orders", as rows: fg_rows.h FgRows), the next one only when the method is not available on this GPU or cannot reach 2x
//     within the budget. The multiplier with the method's base quality (VFG Medium, PushFlow Balanced): the largest M
//     whose output fits the display (fps x M <= refresh x 1.02) and whose predicted p95 GPU cost fits the budget
//     (source interval x the preset's share), with the upscaler at its lowest Auto level; among those the one with the shortest
//     longest on-screen hold, a tie going to the cadence-even one (refresh / (fps x M) within 2 % of a whole number;
//     every M while VRR is active), then to the larger ("highest that fits").
//  2. Then the upgrade to High (PushFlow: Quality) only if it fits at that SAME multiplier with at least 3 ms p95 to
//     spare. A multiplier step is never given up for it. The user's "FG quality" overrides this.
//  3. Then the rest of the budget goes to RTX VSR quality 1 -> 4. Frame generation is never lowered to raise VSR; where the preset
//     starts with VSR's level, the level comes down before 2x is given up, whatever the method (StartPick).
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
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>
#include "candidates.h"   // EngineRowsOn: the host's engine rows at the plan's output size
#include "caps.h"         // Gpu, Caps: what the GPU and the loaded core can do; the per-family / per-method table
#include "methods.h"      // the upscalers and the frame generation methods: rows, orders, tiers, names; the anime upscalers' pick (anime_sr.h)
#include "fg_rows.h"      // f03: the frame generation plan's rows, one per fg.method provider
#include "nr_cost.h"      // Neural Rendering's work sizes and cost
#include "plan_costs.h"   // Costs: this run's copy of the priors, what a measurement teaches it
#include "plan_types.h"   // Display, Source, Running, Choice, the budget and bitrate constants (and the settings)
#include "policy_set.h"   // a16: the preset's start order (StartsBefore); S12: the loaded policy set (OrderOf)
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
// same shot (P55, VfgShotChange.hlsl rule 8), with it On it cuts there as before.
// Pop-in protection (HoldUnexplained, P55, the user's decision 2026-12-03 "separate switch, keep on"): on animation,
// objects no motion explains (smears, objects that appear) are shown as drawn. Its own switch, ON in Auto; before P55
// it rode on Flash protection, so turning that off (b3770df) had removed it.
// Line-art protection is OFF in Auto (P27, 2026-12-03): its per-pixel test compares each generated frame with the nearest
// real frame warped by the camera only, so a character moving against the camera had its in-between outlines replaced
// by flat colour (the Animation On "wet paint" garble; the user's blind pair picked it off). LineArt = On still turns it on.
// These Auto values are data (types.json autoOn, the shipped set: holdUnexplained, and lineart.hold on what is drawn by hand; holdTransients and lineArt off; a
// preset's autoOn / autoOff). lineart.hold (the type; the hold has no setting of its own), item 4: the sign hold (typeset signs, burned-in lines and credits standing over a pan) on animation.
// Film-grain removal: Auto is off as shipped (grainRemoval in no autoOn) until it is proven never worse on clean film and Auto counts its cost; a preset that
// names it in autoOn gets pushcore's own Auto (2: on while the meter has evidence); a pinned On / Off wins.
inline constexpr double kEnlargeFrom = 1.05;   // a picture within 5 % of the output size is not enlarged
struct FgStop { std::wstring text; FgSearch at; };   // why the multiplier stops: words and the search's numbers
// a frame generation plan: its row (fg_rows.h); stop: why no more (at: its search's numbers); every: one frame per refresh, n per source frame (0: none)
struct FgPick { FgRow row{ {}, FgMethod::Vfg }; int mult = 1; int q = 1; std::wstring stop; FgSearch at; int every = 0; };
// NRS7: one work size of NR and its cost. above: larger than the running one, costed with no FG tier hold and no margin waiver (the running
// graph's learned costs were measured at the smaller size)
struct NrSizeStep { int size; double ms; bool above; };
// the words a note gives for a preset's limit (policy.h held): its own, else its kind
inline std::wstring HeldWhy(const policy::Held& h) { return h.note.empty() ? L"the preset's limit" : stored::Wide(h.note); }
// One plan in the making: what PlanWith's setup found out (fixed), what the stages hand to each other, and the costs and fit tests that only read them
struct PlanState {
    const LadderOrder& ord; const Settings& s; const Source& src; const Display& d; const Costs& c; const Gpu& g; const Running& run;   // ord: the policy Decide reads (S11)
    const double fps, budgetMs;
    // routeMs: the armed held-frame route's measured work (only with frame generation: the route runs only there), its own term in every plan with
    // frame generation (round 10, the user's "Count the cost"; RouteWatch says when it is counted). Never in fgScale / base4k / the learned costs
    const double routeMs, hdrMs, animeSrMs;   // hdrMs: SDR to HDR; animeSrMs: the chosen anime upscaler's cost a frame
    const double pixSrc, pixFg;                   // pixels / 4K: the source's, what the upscaler makes and frame generation works on
    const Upscaler method; const int family, level0;   // level0: the upscaler's level every plan starts from
    const bool animation, srOn, atOutput, vsrFirst, hdrToSdr;
    const policy::Facts& facts;   // what the policy data's "when" reads (OrderFacts)
    const policy::Held mostHeld; const int most;   // the preset's limit on the multiplier (a pinned one: a limit that holds pins), as a multiplier; 0: none

    int level = level0;       // the upscaler's level: RTX VSR 1..4, 1 for the others, 0 off
    int visTier = 0;          // Prefer visuals' VFG quality: 0 High; 1 Medium (no RTX VSR level lets High reach 2x); 2 Low (none lets Medium either)
    double debandMs = 0;      // the deband while it counts
    double holdMs = 0;        // the sign hold while it is on (per source frame)
    double linePerGenMs = 0;  // line-art protection while it is on: it composes on every generated frame
    double nrMs = 0;          // NR at the work size being planned
    bool nr = false, nrAboveRunning = false;   // NRS6: NR is in the plan the fit tests see; at a size above the running one (NrSizeStep.above)
    std::vector<NrSizeStep> nrSteps;   // NRS7: the sizes NR may take, largest first (empty = its size does not move)
    size_t nrStep = 0;        // the one taken

    bool coreTm(int m) const { return hdrToSdr && (s.hdrToSdr == HdrToSdr::PushMpc || (s.hdrToSdr == HdrToSdr::Auto && CoreToneMapCheaper(c, m, pixFg, pixSrc))); }
    double show(int m) const { return core() ? ShowCost(c, d, hdrToSdr, coreTm(m), m, pixFg, pixSrc) : g.shownMs4k * pixFg * c.card * std::max(1, m); }   // another engine's host: its per-shown fact (an engine row keeps its own in its cost)
    double lines(int m) const { return linePerGenMs * std::max(0, m - 1); }
    double vsr(int l) const { return srOn ? VsrCost(c, l, atOutput, pixFg, family, method, animeSrMs) : 0.0; }
    bool core() const { return g.stages & settings::kStage_core; }   // pushcore's graph runs: its base work and the cut guard count
    double guardMs() const { return core() ? c.guardScore * c.card : 0.0; }   // the cut guard's test (with frame generation)
    double base() const { return (core() ? c.base4k * pixFg * c.card : 0.0) + debandMs + holdMs + (nr ? nrMs : 0) + hdrMs; }
    // the plan at mm: frame generation, the cut guard's test (always with it), the renderer's work for mm shown frames. P597 (B): its frame generation cost is rung 2's per-pair cost for the running tier (Rung2Carries)
    double at(const FgRow& r, int q, int mm) const { return base() + vsr(level) + fgMs(r, Rung2Carries(run, r.stored, q, mm) ? q - 1 : q, mm) + guardMs() + show(mm) + lines(mm) + routeMs; }
    // the row's GPU time at mm: a stored method's FgCost, an engine row's measured cost (none for a CPU row: its own budget, fits)
    double fgMs(const FgRow& r, int q, int mm) const { return !r.engine ? FgCost(c, r.stored, q, mm, pixFg) : r.cost.cpu ? 0.0 : r.cost.At(mm); }
    // the chosen plan (row: its row) without its upscaler and the cut guard
    double rest(const FgRow& row, const Choice& r) const { return base() + fgMs(row, r.fgQuality, r.multiplier) + show(r.multiplier) + lines(r.multiplier) + r.routeMs; }
    // NRS6: the margin for FG beside NR (kNrFgMargin4kMs), waived for the running tier (the deband / sign-hold checks plan without NR)
    double nrMargin(const FgRow& r, int q, int mm) const { return nr && mm >= 2 && (nrAboveRunning || !IsRunningTier(run, r.stored, q, mm)) ? kNrFgMargin4kMs * pixFg : 0.0; }
    double tierHold(const FgRow& r, int q, int mm) const { return nrAboveRunning ? 0.0 : TierHoldMs(run, r.stored, q, mm); }
    double spare(int mm) const { return EveryRefresh(d.refreshHz, d.vrr, fps * mm) ? kFixedRefreshSpareMs : 0.0; }   // one new frame per refresh on a fixed refresh needs more
    // the one fit test, for one (method, quality, multiplier), one budget per resource (a CPU row's cost against the same share of CPU
    // time). P583: the running tier keeps its multiplier within kTierHoldMs
    bool fits(const FgRow& r, int q, int mm) const { return at(r, q, mm) + spare(mm) + nrMargin(r, q, mm) <= budgetMs + tierHold(r, q, mm) && (!r.cost.cpu || r.cost.At(mm) + spare(mm) <= budgetMs); }
    // every refresh its own frame (an anyPhase row, n per source frame): its pairs on its resource, beside the GPU work
    bool fitsEvery(const FgRow& r, int n) const { return base() + vsr(level) + (r.cost.cpu ? 0.0 : r.cost.Pairs(n)) <= budgetMs && (!r.cost.cpu || r.cost.Pairs(n) <= budgetMs); }
    policy::Held held(const char* type, bool pinned) const { return policy::held(ord.types, ord.policy, type, facts, pinned); }
    int cap() const { return most && s.autoCap >= 2 ? std::min(most, s.autoCap) : most ? most : s.autoCap; }   // Auto's cap on the multiplier: the preset's limit, the delivery cap (0: none)
    // CAD-7: part B's built multiplier at mm x fps (pass 0 and the outcome gate): the whole count for every seen cadence (0 = none); the live cap (LiveMax
    // with cap()) binds only where k must change live (above mm); one seen cadence = fps is never capped
    int built(const FgRow& r, int mm) const
    {
        const int u = BuiltMult(fps * mm, src.cad, src.nCad, g.core.Max());
        return u > mm && u > LiveMax(r.liveMax, g, srOn && method == Upscaler::IntelVsr, cap()) ? 0 : u;
    }
};
template <class Tx> inline int PickMultiplier(const PlanState& p, const FgRow& m, int q, FgStop& stop)
{
    const Settings& s = p.s; const Display& d = p.d; const Gpu& g = p.g;
    const std::wstring route = p.routeMs > 0 ? Tx::F(L", {:.1f} ms of it the held-frame route", p.routeMs) : std::wstring();
    // "Highest that fits": among the multipliers that fit the display and the budget, the best on this screen (cadence.h
    // BestOnScreen). So an even multiplier wins whenever it is as smooth (5x over 6x-8x at 240 Hz), but Auto never drops to a
    // much lower one just for evenness (High at 240 Hz: 4x, uneven, holds 12.5 ms; 2x, even, would hold 20.8 ms).
    int skipped = 0;
    const int top = m.autoMax > 0 ? std::min(m.autoMax, m.max) : m.max;   // the most Auto takes from this row
    const int maxM = p.cap() >= 2 ? std::min(top, p.cap()) : top;
    int pass = p.src.nCad ? 0 : 1;   // CAD-3b6: pass 0 keeps only a whole count for every seen cadence (part B); none kept but some skipped: pass 1 = part A (today's loop)
    MultSearch r;
    for (;; ++pass) {
        r = SearchMultiplier(p.fps, d.refreshHz, d.vrr, maxM, [&](int mm) { return p.fits(m, q, mm); }, [&](int mm) { if (pass || p.built(m, mm)) return true; ++skipped; return false; });
        if (pass || r.on.k >= 2 || !skipped) break;
    }
    const BestOnScreen& on = r.on; const int lastFit = r.lastFit, mm = r.stopAt;
    std::wstring brk;
    if (r.overRefresh) brk = Tx::F(L"refresh {:.2f} Hz ({}x would be {:.1f} fps)", d.refreshHz, mm, p.fps * mm);
    else if (mm) {
        const double cost = p.at(m, q, mm), room = p.budgetMs + p.tierHold(m, q, mm);
        const std::wstring need = cost > room ? std::wstring() : cost + p.spare(mm) > room ? Tx::F(L"; a new frame on every refresh of a fixed {:.2f} Hz needs {:.0f} ms spare", d.refreshHz, p.spare(mm))
                                : Tx::F(L"; frame generation beside NR needs {:.1f} ms spare", p.nrMargin(m, q, mm));
        brk = Tx::F(L"GPU budget ({} {}x would take {:.1f} of {:.1f} ms{}{})", FgMethodLabel(m.stored, g), mm, cost, p.budgetMs, route, need);
    }
    int best = r.best;
    if (brk.empty()) brk = maxM < top ? maxM == p.most ? Tx::F(L"{}x: {}", maxM, HeldWhy(p.mostHeld)) : Tx::F(L"{}x: Auto's cap after late frames in this file (delivery check or FG ladder hold)", maxM)
                         : maxM < m.max ? Tx::F(L"{}x, the most Auto takes from {} here", maxM, FgMethodLabel(m.stored, g))
                                                    : Tx::F(L"{}", MostOf(FgMethodLabel(m.stored, g), maxM));
    if (best >= 2 && !on.even) brk = Tx::F(L"{}x is uneven at {:.2f} Hz but holds shortest ({:.1f} ms); next: {}", best, d.refreshHz, on.holdMs, brk);
    else if (lastFit > best) brk = Tx::F(L"cadence at {:.2f} Hz ({}x would not show frames shorter); next: {}", d.refreshHz, lastFit, brk);
    if (const int fl = std::min(p.run.ladderFloor, maxM); fl > best) { brk = Tx::F(L"{}x: the FG ladder's half holds it (multiplier floor, per-frame cost first); {}", fl, brk); best = fl; }   // CAD-23
    stop = { pass && p.src.nCad ? L"part A, no whole count for every seen cadence; " + brk : brk, { mm, lastFit, r.overRefresh } };
    return best;
}
// the first method of the order that reaches 2x (Running.atLeast), with its quality; where none does, the one with the highest multiplier. An entry
// that gives way (FgRow.givesWay) is kept only where no later one makes more frames, if the multiplier ranks first
template <class Tx> inline FgPick PickMethod(const PlanState& p)
{
    const Settings& s = p.s; const Gpu& g = p.g;
    const int need = p.run.atLeast; FgPick k{ FgRowOn({ {}, FgMethod::Vfg }, g, s.fgQuality) };   // no pick: VFG's facts with no provider
    // a16: the preset's start order: FG quality protected before the multiplier (Prefer visuals' built-in) or after it (Prefer smoothness')
    const bool qualityFirst = StartsBefore(p.ord, "fg.quality", "fg.multiplier"), framesFirst = !qualityFirst || s.smoother >= 2;
    const FgMethod only = LadderHolds(p.ord, p.run, "fg.method") && s.fgMethod == FgMethod::Auto ? FgMethod(p.run.fgRunningMethod) : FgMethod::Auto;   // S11 walk rule: the running method only (none: Auto = 0)
    if (s.smoother == kOff) { k.stop = L"off"; return k; }
    const policy::Facts& facts = p.facts;   // a15: the policy data's order for this GPU and content (AutoOrder), its row's note
    std::vector<FgRow> order = FgRows(p.ord.types, p.ord.policy, facts, g, s.fgQuality);   // f03: the plan's rows; a held method: its own entry's, else the bare one
    if (only != FgMethod::Auto) { std::erase_if(order, [&](const FgRow& r) { return r.stored != only; }); if (order.empty()) order.push_back(FgRowOf(p.ord.types, only, g, s.fgQuality)); }
    std::wstring notes;
    if (const policy::OrderRow* r = policy::row(p.ord.policy, "fg.method", facts); r && !r->note.empty() && s.fgMethod == FgMethod::Auto) notes = stored::Wide(r->note) + L"; ";
    if (s.fgMethod != FgMethod::Auto) {
        if (const FgRow pin = FgRowOf(p.ord.types, s.fgMethod, g, s.fgQuality); pin.available) order.insert(order.begin(), pin);
        else notes = Tx::F(L"{} not available ({}); ", FgMethodLabel(s.fgMethod, g), pin.reason);
    }
    for (size_t i = 0; i < order.size(); ++i) {
        const FgRow& row = order[i]; const FgMethod m = row.stored;
        if (i > 0 && m == order[0].stored && s.fgMethod != FgMethod::Auto) continue;
        if (!row.available) { notes += Tx::F(L"{} not available ({}); ", FgMethodLabel(m, g), row.reason); continue; }
        const Tiers t = row.tiers;
        // a row that renders any timestep per refresh: Auto takes one frame per refresh where its pairs fit (else the search below)
        if (s.smoother == kAuto && row.anyPhase)
            if (const int n = int(std::ceil(p.d.refreshHz / p.fps)); p.fitsEvery(row, n)) { k.row = row; k.q = t.base; k.every = n; k.stop = notes + Tx::F(L"every refresh its own frame ({} per source frame)", n); return k; }
        FgStop stop;
        int q = t.base;
        int mult = s.smoother != kAuto ? std::min({ s.smoother, row.max, p.most ? p.most : row.max }) : PickMultiplier<Tx>(p, row, q, stop);
        // a pinned multiplier that is cut: the method's most, else the preset's limit. Kept in a plan without text: a host that words its own plan says this one
        if (s.smoother > mult) stop.text = mult == row.max ? MostOf(FgMethodLabel(m, g), row.max, s.smoother) : std::to_wstring(mult) + L"x: " + HeldWhy(p.mostHeld);
        // Prefer visuals: the method's top quality at the highest multiplier that fits. VFG runs at High (the user,
        // 2026-12-02: "Prefer Visuals goes for VFG at high"); where High cannot reach 2x here, StartPick lowers RTX VSR's
        // level until it does. Other methods (PushFlow Quality): the top quality where it reaches 2x, else their
        // base quality
        bool vfgVisuals = false;
        if (qualityFirst && m == FgMethod::Vfg && s.fgQuality == FgQuality::Auto) {
            // a card too weak for VFG High at 2x at any RTX VSR level: VFG Medium, else VFG Low (StartPick sets the tier)
            vfgVisuals = true; q = p.visTier == 2 ? t.fallback : p.visTier == 1 ? t.base : t.upgrade;
            if (s.smoother == kAuto) { stop = {}; mult = PickMultiplier<Tx>(p, row, q, stop); }
            // a pinned multiplier stays ("pinned values win"); the quality is Auto's: the highest that fits there, else Low
            else if (s.smoother != kOff && p.visTier == 0) {
                q = t.fallback;
                for (const int cand : {t.upgrade, t.base}) if (cand >= 0 && p.fits(row, cand, mult)) { q = cand; break; }
            }
        } else if (s.smoother == kAuto && qualityFirst && t.upgrade >= 0) {
            FgStop s2; const int m2 = PickMultiplier<Tx>(p, row, t.upgrade, s2);
            if (m2 >= need) { mult = m2; q = t.upgrade; stop = s2; }
        }
        // Prefer smoothness: the lowest quality (VFG Low, PushFlow Fast) where it reaches a higher multiplier
        if (s.smoother == kAuto && !qualityFirst && t.fallback >= 0 && t.fallback != kDlssgLiteQ && mult >= 2) {
            FgStop s2; const int m2 = PickMultiplier<Tx>(p, row, t.fallback, s2);
            if (m2 > mult) { mult = m2; q = t.fallback; stop = s2; }
        }
        // Prefer smoothness with a pinned multiplier: the base quality where it fits there, else the lowest (the multiplier stays)
        if (s.smoother >= 2 && !qualityFirst && s.fgQuality == FgQuality::Auto && t.fallback >= 0 && t.fallback != kDlssgLiteQ && !p.fits(row, q, mult)) q = t.fallback;
        if (vfgVisuals) {}   // Prefer visuals' VFG tiers are decided above
        else if (s.smoother == kAuto && mult < 2 && t.fallback >= 0) { FgStop s2; const int m2 = PickMultiplier<Tx>(p, row, t.fallback, s2); if (m2 >= 2) { mult = m2; q = t.fallback; stop = s2; } }
        // DLSS-G FG Lite: taken when it reaches a higher multiplier than standard DLSS-G (a card where standard does not fit)
        else if (s.smoother == kAuto && m == FgMethod::Dlssg && t.fallback == kDlssgLiteQ) {
            FgStop s2; const int m2 = PickMultiplier<Tx>(p, row, kDlssgLiteQ, s2);
            if (m2 > mult) { mult = m2; q = kDlssgLiteQ; stop = s2; }
        }
        if (mult > k.mult) { k.row = row; k.mult = mult; k.q = q; k.stop = notes + (stop.text.empty() ? L"fixed" : stop.text); k.at = stop.at; }
        else if (k.mult < 2) k.at = stop.at;   // none reached 2x yet: the latest row's search says why
        if (mult >= need) { if (framesFirst && row.givesWay) continue; return k; }
        notes += Tx::F(L"{} cannot reach {}x ({}); ", FgMethodLabel(m, g), need, stop.text);
        if (s.fgMethod != FgMethod::Auto && m == s.fgMethod) break;   // a forced method: no other
    }
    if (k.mult < 2) k.stop = notes.empty() ? L"no frame generation method on this GPU" : notes;
    return k;
}
// the ONE frame generation plan (rules 1-3 and Prefer visuals' VFG step-down): the final method, multiplier and quality
// for a cost base, and RTX VSR's level for it (from its entry value on every call). Every admission test (deband,
// line art and sign hold below) compares this final outcome, so no preset path can cost a frame generation step behind a guard's back
template <class Tx> inline FgPick StartPick(PlanState& p)
{
    const Settings& s = p.s; const Gpu& g = p.g; p.level = p.level0; p.visTier = 0;
    FgPick fg = PickMethod<Tx>(p);
    // RTX VSR comes down one level at a time before 2x is given up, whatever the method (F04-28), for two goals in order. First VFG where
    // Auto may take it: Prefer visuals goes for VFG at High (the user, 2026-12-02), VSR as high as VFG High allows. Where no level lets VFG
    // High reach 2x (a weak card): VFG Medium the same way from the top level down, else VFG Low the same way, each at the full
    // multiplier it reaches at its level (the user, 2026-12-02: "Fall back to Medium", "Yes, step down", "Yes, allow
    // Low"; "dropping VFG's quality level hurts more than the upscaler's quality level"). Where no VFG quality reaches 2x at any level: any
    // method, at its top quality next to the entry level, else next to the highest level that lets one reach 2x
    const bool vfgAuto = g.has(kCapVfg) && (s.fgMethod == FgMethod::Auto || s.fgMethod == FgMethod::Vfg) && s.fgQuality == FgQuality::Auto;
    const bool stays = fg.row.staysAt2x && fg.mult >= 2;   // the pick's order entry says so: RTX VSR is not lowered for VFG
    const int lowest = policy::LevelAt(p.ord.types, "upscale.level", policy::kLowest);
    if (p.vsrFirst && s.smoother != kOff) {
        const int top = policy::LevelAt(p.ord.types, "upscale.level", 0);
        const FgPick entry = fg; const int entryLevel = p.level;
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
        std::wstring without;   // what the goals before this one tried
        for (const bool vfg : { true, false }) {
            if (vfg && (!vfgAuto || stays)) continue;
            const auto reached = [&] { return (!vfg || fg.row.stored == FgMethod::Vfg) && fg.mult >= p.run.atLeast; };
            for (const int tiers = vfg ? kVfgTiers : 1;; ++p.visTier, p.level = top, fg = PickMethod<Tx>(p)) {
                while (p.level > lowest && !reached()) { --p.level; fg = PickMethod<Tx>(p); }
                if (reached() || p.visTier == tiers - 1) break;
            }
            if (reached()) {
                if (p.visTier > 0) without = Tx::F(L"{} cannot reach 2x; VFG {} {}x at RTX VSR level {}; ", tried(p.visTier), QualityName(fg.row.stored, fg.q), fg.mult, p.level);
                break;
            }
            p.visTier = 0; p.level = entryLevel; fg = entry;
            if (vfg) without = tried(kVfgTiers) + L" cannot reach 2x at any RTX VSR level; ";
        }
        fg.stop = without + fg.stop;
    }
    // no frame generation next to RTX VSR's top level (Prefer visuals): RTX VSR takes the highest level whose
    // plan fits the budget (the fill below raises it from the lowest); the top one alone may not fit on a weak card
    if (p.vsrFirst && fg.mult < 2) p.level = lowest;
    return fg;
}
// NRS7 (the user, 12-07): NR priority Performance's work size is the rung after RTX VSR's level and before frame generation's
// quality and multiplier (LAD1 order): the largest step whose final plan keeps the smallest step's FG method and quality at
// its multiplier or more (when that is 2x or more). The search costs a step above the running size with kNrSizeUpSpareMs
// more; the chosen step plans at its own cost
// In: the prices and nrSteps. Out: the plan; nrStep, nrMs and level for it
template <class Tx> inline FgPick PlanFg(PlanState& p, bool withNr)
{
    p.nr = withNr; p.nrStep = 0;
    auto at = [&](size_t i, bool search) {
        if (withNr && i < p.nrSteps.size()) { p.nrAboveRunning = search && p.nrSteps[i].above; p.nrMs = p.nrSteps[i].ms + (p.nrAboveRunning ? kNrSizeUpSpareMs : 0.0); }
        return StartPick<Tx>(p);
    };
    if (withNr && p.nrSteps.size() > 1)
        if (const FgPick w = at(p.nrSteps.size() - 1, true); w.mult >= 2)
            for (FgPick k; p.nrStep + 1 < p.nrSteps.size(); ++p.nrStep)
                if (k = at(p.nrStep, true); k.mult >= w.mult && k.row.stored == w.row.stored && k.q == w.q) break;
    return at(p.nrStep, false);
}
// The fill: what is left after the frame generation plan (in r) goes to its quality, then to RTX VSR's level; it never changes the multiplier.
// Out: r.fgQuality, r.deband (the ladder's last code), r.routeMs, the level. row: the picked one
template <class Tx> inline void FillBudget(PlanState& p, Choice& r, const FgRow& row)
{
    const Settings& s = p.s; const Gpu& g = p.g;
    // --- the quality upgrade at the same multiplier (Auto quality only)
    if (r.multiplier >= 2 && s.fgQuality == FgQuality::Auto) {
        const Tiers t = TiersOf(r.fgMethod, s.fgQuality, g);
        if (t.upgrade >= 0 && r.fgQuality == t.base) {
            const double up = p.base() + p.vsr(p.level) + p.fgMs(row, t.upgrade, r.multiplier) + p.show(r.multiplier) + p.lines(r.multiplier) + p.routeMs;
            const double spare = HoldSpareMs(p.ord, "fg.quality", kHighSpareMs);   // a16 #10: the preset's fg.quality hold
            if (up <= r.budgetMs - spare) { r.fgQuality = t.upgrade; r.qualityNote = Tx::F(L"{} ({:.1f} ms of {:.1f}, {:g} ms spare)", QualityName(r.fgMethod, t.upgrade), up, r.budgetMs, spare); }
            else r.qualityNote = Tx::F(L"{} ({} at {}x would take {:.1f} of {:.1f} ms; it needs {:g} ms spare)", QualityName(r.fgMethod, t.base),
                                             QualityName(r.fgMethod, t.upgrade), r.multiplier, up, r.budgetMs, spare);
        } else r.qualityNote = QualityName(r.fgMethod, r.fgQuality);
    } else if (r.multiplier >= 2) r.qualityNote = std::wstring(QualityName(r.fgMethod, r.fgQuality)) + L" (your choice)";

    // P801 (C2): the FG ladder's code 5 = Auto's deband off, the last per-frame-cost rung. After frame generation and its quality are
    // planned (the freed time never raises them: LadderCostNext needs the same FG plan; the one exception: Decide's pin walk, a pin is the user's value) and before fixedCost; a pinned deband keeps it
    // P809: not where a limit of the preset turns the deband off anyway (code 5 would plan the same graph and give up once)
    if (CostTier(p.ord, "deband", p.run.ladderUpCap) > 0 && r.deband && s.deband == kAuto && !p.held("deband", false).tier) {
        p.debandMs = 0; r.deband = false; r.debandNote = L"off for now, to keep the frame rate";
    }

    // --- the rest goes to VSR (Auto): raise 1 -> 4 while it fits; frame generation is never lowered for it
    r.routeMs = r.multiplier >= 2 ? p.routeMs : 0.0;
    const double fixedCost = p.rest(row, r);
    if (s.sharper == kAuto && !p.atOutput && p.method == Upscaler::Rtx) {
        // with frame generation the cut guard's test runs too (added to the plan below): every preset's fill counts it,
        // so a raised level never takes its plan over the budget
        const double guardMs = r.multiplier >= 2 ? p.guardMs() : 0.0;
        // P676: the ladder's per-frame-cost cap (Auto's level only; a pinned level never reaches here)
        const int lvMax = policy::LevelAt(p.ord.types, "upscale.level", CostTier(p.ord, "upscale.level", p.run.ladderUpCap));   // P801: codes from the lowest level's on keep it (the policy's rungs)
        while (p.level < lvMax && fixedCost + guardMs + p.vsr(p.level + 1) <= r.budgetMs) ++p.level;
        if (p.level > lvMax) p.level = lvMax;
    }
}

// the plan with one upscaler (Decide picks it); Anime where no model suits the picture: no plan, srMethod says so
template <class Tx> inline Choice PlanWith(const LadderOrder& ord, const Settings& s, const Source& src, const Display& d, const Costs& costsIn, const Gpu& g, const Running& run, const Upscaler want)
{
    Upscaler method = want;
    Choice r; r.costCode = run.ladderUpCap; wire::Resolve(s, r.wire.v);   // the wire rows: the user's pinned words (policy values join here, B1)
    Costs c = costsIn;
    // the family's priors (logic/auto/caps.h kFamilies, where each is explained) until the running graph has measured them
    const FamilyFacts& fam = FactsOf(g.family);
    if (!c.learnedVsr) { c.vsrScale *= fam.vsr; c.fsrSr *= g.has(kCapHlxFsr4) ? fam.fsrSr * fam.hlxSr : fam.fsrSr; }
    for (int k : { int(kKeyDlssg), int(kKeyDlssgLite) }) if (!c.fgLearned[k]) c.fgScale[k] *= fam.dlssg;
    c.nvofTuring = fam.turing;
    const double fps = src.fps > 1 ? src.fps : 23.976;
    r.budgetMs = 1000.0 / fps * policy::NumberOf(ord.policy, policy::Num::Share);   // the preset's share (data, the same value on every route)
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
    policy::Facts facts = OrderFacts(g, c, r.animation, BatteryFact(d, s)); facts.merge(SourceFacts(ord.policy, src, r.animation, r.drawnCg));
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

    // the Intel self-tests' measurements are the priors (absolute: measured on this GPU)
    if (g.ivsrMs4k > 0 && !c.ivsrMeasured) { c.ivsrSr = g.ivsrMs4k; c.ivsrMeasured = true; }
    if (g.vplMs1080 > 0 && !c.vplMeasured) { c.vplFi = g.vplMs1080; c.vplMeasured = true; }
    if (g.xessMs4k > 0 && !c.xessMeasured) { c.xessSr = g.xessMs4k; c.xessMeasured = true; }
    if (g.xefgMs4k > 0 && !c.xefgMeasured) { c.xefgPerFrame = g.xefgMs4k; c.xefgMeasured = true; }
    // --- the upscaler: the user's choice when this GPU can run it, else the one that runs in its place, with the reason
    const UpRow& picked = UpRowOf(s.upscaler);
    const std::wstring methodNote = s.upscaler == Upscaler::Auto || method == s.upscaler ? L"" : Tx::F(L" ({}: {})", picked.name, g.reason[picked.cap]);

    // --- output size: VSR to the target, or the source size (a source at or above the target: artifact reduction)
    const Extent target = g.target.h ? g.target : TargetExtent(s.target, d.height);   // f04: a host that names its own output box, else the setting's
    const double scale = std::min(double(target.w) / src.w, double(target.h) / src.h);
    const bool fillsScreen = !g.target.h && s.target == UpscaleTarget::Screen && d.height < 1440 && std::min(double(d.width) / src.w, double(d.height) / src.h) <= kEnlargeFrom;
    const bool atOutput = scale <= kEnlargeFrom || (fillsScreen && s.sharper == kAuto);
    uint32_t upW = src.w, upH = src.h;
    if (!atOutput) { upW = Even(src.w * scale); upH = Even(src.h * scale); }

    // --- anime upscalers (anime_sr.h): animation only, and only when the picture is enlarged (they are 2x / 4x
    // models, no artifact reduction at the output size). Asked for (Upscaler Anime): the setting's model or Auto's; Auto:
    // the best fitting one where the driver's Video Super Resolution (RTX VSR, ZLUDA VSR, Intel VSR) is not available, and
    // before it once the verdict sets kAnimeSrBeforeDriverVsr (content_detect.h, every player); HDR by AutoAnimeSrTakesTransfer
    // (pushcore feeds the model its SDR-like proxy: allowed)
    r.animeModel = -1; double animeSrMs = 0;
    // Upscaler Anime is a pin (pinned values win): it runs from the first frame on any content the GPU can enlarge,
    // without waiting for the drawn-animation verdict; Auto's own choice still waits for it
    const bool asked = s.upscaler == Upscaler::Anime;
    if (g.has(kCapAnimeSr) && (asked || (r.animation && r.policy.animeUpscaler)) && !atOutput && src.h <= kFullHdH) {
        const bool driverVsr = g.has(kCapRtxVsr) || g.has(kCapIvsr);   // the driver VSRs this Auto runs (RTX VSR, Intel VSR)
        const bool autoWants = s.upscaler == Upscaler::Auto && CostTier(ord, "upscale.anime", run.ladderUpCap) == 0 && pushmpc::content::AutoAnimeSrBesideVsr(driverVsr, src.h) &&
                               pushmpc::content::AutoAnimeSrTakesTransfer(pushmpc::content::AnimeSrFeed::PushcoreProxy, src.hdr ? 16 : 1);
        // the _DS (denoise + sharpen) variants only where the policy allows them (hand-drawn): on rendered CG they are
        // further from the master than the default scaler (measured), so the plain model even at a low bitrate
        // pinned with no model inside the share (pinned values win): the lightest one, over the budget (the note says so)
        const AnimeSrPick pick = PickAnimeSrOrLightest(src.w, src.h, upW, upH, src.fps, lowBitrate && r.policy.animeUpscalerDs, c.card, c.animeSrLearned,
                                                       asked ? AnimeSrModelIndex(s.animeModel) : -1, asked);
        r.animeSrNote = asked ? L"pinned: " + pick.note : pick.note;
        if (!asked) r.animeSrSkipLearned = AnimeSrSkippedByLearned(pick, src.w, src.h, upW, upH, src.fps, lowBitrate && r.policy.animeUpscalerDs, c.card, c.animeSrLearned);
        if ((asked || autoWants) && method == Upscaler::Anime && pick.model >= 0) {
            r.animeModel = pick.model; animeSrMs = pick.ms;
            if (!asked && driverVsr) r.animeSrNote += Tx::F(L"; before the driver's Video Super Resolution: drawn, above DVD size ({} lines)", src.h);
        }
        else if (!asked && s.upscaler != Upscaler::Auto && pick.model >= 0)   // P324: the pin is the reason, not the size
            r.animeSrNote = L"candidate " + pick.note + L"; Upscaler pinned to " + UpscalerName(s.upscaler);
        else if (!asked && !autoWants && pick.model >= 0) r.animeSrNote = L"candidate " + pick.note + Tx::F(L"; the driver's Video Super Resolution stays first at DVD size and below ({} lines)", src.h);
        else if (autoWants && driverVsr && pick.model < 0) r.animeSrNote = L"none fits beside the rest (" + pick.note + L"); the driver's Video Super Resolution instead";
    } else if (asked) {
        r.animeSrNote = !g.has(kCapAnimeSr) ? L"pinned, not available" : src.h > kFullHdH ? L"pinned, not used: the source is above 1080 lines" : L"pinned, not used: the picture is not enlarged";
    }
    if (method == Upscaler::Anime && r.animeModel < 0) method = UpscalerThatRuns(g, Upscaler::Auto);
    r.srMethod = method;
    if (method != want && s.upscaler == Upscaler::Auto) return r;
    const bool rtxSr = method == Upscaler::Rtx;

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

    // --- sharpening: fixed level, Off, or Auto (starts at level 1; artifact reduction only on a low bitrate, RTX only)
    // (a pass of pushcore's sr stage: another engine's host only enlarges)
    bool srOn = false; int level = 0;
    if (s.sharper == kOff || method == Upscaler::Off) { srOn = false; }   // Off: no upscaler runs on this host (UpscalerThatRuns)
    else if (s.sharper != kAuto) { srOn = !(atOutput && !(rtxSr && (g.stages & settings::kStage_sr))); level = srOn ? s.sharper : 0; }
    else if (!atOutput) { srOn = true; level = policy::LevelAt(ord.types, "upscale.level", policy::kLowest); }
    else { srOn = false; } // decided after frame generation
    if (!rtxSr && srOn) level = 1;   // FSR / NIS have no levels
    // the Auto preset: Prefer visuals gives RTX VSR its top level BEFORE frame generation is planned; Prefer smoothness
    // gives it what frame generation leaves (the ladder below). VSR costs little next to frame generation (cost table,
    // 1080p to 4K: level 4 about 2.4 ms standard / 4.4 ms high bitrate; VFG High 4x about 26 ms)
    // a16: the start order's upscaler level before the multiplier (Prefer visuals' built-in)
    const bool vsrFirst = StartsBefore(ord, "upscale.level", "fg.multiplier") && s.sharper == kAuto && rtxSr && srOn && !atOutput;
    if (vsrFirst) level = policy::LevelAt(ord.types, "upscale.level", run.pinWalk ? CostTier(ord, "upscale.level", run.ladderUpCap) : 0);   // F04-19: a pin walk's code frees time for the pick
    const bool upscaled = srOn && !atOutput;   // W4f: NR's work size below (NR runs on the SR output)
    const double pixFg = upscaled ? Pix(upW, upH) : Pix(src.w, src.h);

    // --- HDR to SDR (an HDR source with Windows HDR off): who tone-maps, and the renderer's work per shown frame
    const bool hdrToSdr = src.hdr && !d.hdr;
    const double pixSrc = Pix(src.w, src.h);

    // --- VSR style: the user's where this card loads it (its files: kCapVsrFamilies; the streaming style: the GPU table's family row), or Auto
    int family = int(VsrStyle::Standard);
    std::wstring styleNote;
    if (rtxSr && !atOutput) {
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
    r.srFamily = family;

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

    // NR cost by family until measured (heavy on RTX 30 and on the RX 7000 worker)
    // (W4c: a learned cost replaces it below, NrPlanMs, at the plan's NR work size and temporal flag)
    auto nrPriorOf = [&](double nrMs) { return fam.nrMs > 0 ? fam.nrMs : nrMs * fam.nr; };
    Gpu sized; if (!g.engineRows.empty()) { sized = g; sized.engineRows = EngineRowsOn(g.engineRows, ord.policy, fps, pixFg); }
    const policy::Held most = policy::held(ord.types, ord.policy, "fg.multiplier", facts, s.smoother != kAuto);
    PlanState p{ ord, s, src, d, c, g.engineRows.empty() ? g : sized, run, fps, r.budgetMs, RouteMeanMs(src.route), r.hdr ? (r.hdrItm ? c.itm4k : c.hdr4k * c.card) * pixFg : 0, animeSrMs, pixSrc, pixFg,
                 method, family, level, r.animation, srOn, atOutput, vsrFirst, hdrToSdr, facts, most, most.tier ? policy::LevelAt(ord.types, "fg.multiplier", most.tier) : 0 };
    p.debandMs = deband ? DebandCost(c, r.debandStrength, src.w, src.h) : 0.0;
    p.nrMs = nrPriorOf(c.nrMs);

    // Auto's deband gives way to the holds below (line art, sign hold), to Neural Rendering and to frame generation: its cost counts after all three
    const bool debandAuto = deband && s.deband == kAuto;
    const double debandAutoMs = debandAuto ? std::exchange(p.debandMs, 0.0) : 0.0;
    r.grainRemoval = AutoSwitch(s.grainRemoval, false, policy::AutoOn(ord.policy, "grainRemoval", facts));
    r.grainStrength = s.grainStrength;
    r.grainNote = s.grainRemoval == kOff ? L"off" : s.grainRemoval != kAuto ? L"on (pinned)" : r.grainRemoval ? L"Auto: on while grain is measured" : L"Auto: off until its checks on clean film are done";

    // line-art protection and the sign hold stay on; the multiplier drops to the highest that fits with them (round 11, the
    // user's "Allow the multiplier to drop", 2026-11-30; before it they gave way to a frame generation step). They go
    // only where keeping them would leave no frame generation at all: they act on generated frames only. pushcore still
    // drops them at run time when the measured p95 has no room (its safety net, not the plan)
    constexpr uint32_t kLineOrSigns = PUSHCORE_HOLD_LINE_ART | PUSHCORE_HOLD_SIGNS;
    if (r.holdFlags & kLineOrSigns) {
        const int without = PlanFg<Tx>(p,false).mult;
        // round 12b: no line-art prior when the counted route term measured the line-art compose (it runs inside the
        // hold compose: RouteCost.lineInCompose); the prior stays for a plan without that measurement
        p.linePerGenMs = (r.holdFlags & 2u) && !RouteCountsLineArt(src.route) ? kLineArtMs4k * pixFg * c.card : 0.0;
        // the sign hold: its measured cost once learned (round 12b, LearnRest; kept out of base4k), else the prior
        p.holdMs = (r.holdFlags & 4u) ? c.signs4k * pixFg * c.card : 0.0;
        const int with = PlanFg<Tx>(p,false).mult;
        const wchar_t* what = (r.holdFlags & kLineOrSigns) == kLineOrSigns ? L"line art and sign hold" : (r.holdFlags & 2u) ? L"line art" : L"sign hold";
        if (with < 2 && without >= 2) { r.holdFlags &= ~kLineOrSigns; p.holdMs = 0; p.linePerGenMs = 0; r.animModeNote += Tx::F(L"; {} off (with them no frame generation would fit)", what); }
        else if (with < without) r.animModeNote += Tx::F(L"; {} kept at {}x ({}x without them)", what, with, without);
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
            r.cleanNote = !a.on ? Tx::F(L"off, {}: {}", NrPresetStr(s.nrPreset), a.why)
                        : g.nrDials ? Tx::F(L"on, {} ({})", NrPresetStr(s.nrPreset), a.why)
                        : Tx::F(L"on, engine default look (this engine cannot take preset settings; {})", a.why);
        }
    }
    else if (s.cleanUp != kNrCustom) { r.cleanNote = L"off"; }
    else if (!g.has(kCapNr)) { r.cleanNote = L"off, " + g.reason[kCapNr]; }
    else { nr = true; r.cleanNote = L"on"; }
    // a limit of the preset on NR (the user's own choice, so one that holds pins): the FG plan never counts it (B2M finding 1)
    if (const policy::Held h = p.held("nr.on", true); nr && h.tier) { nr = false; r.nrAuto = false; r.cleanNote = L"off (" + HeldWhy(h) + L")"; }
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
    // NRS7 (the user, 12-07): NR priority Performance's size rung (PlanFg): the preset's size, then each smaller step (by work
    // Mpx). The measured-cost re-plan runs this same code, so over budget at run time lowers NR's size instead of the
    // multiplier. NR priority Visuals, Custom and an older core never move the size.
    if (nrDialsRun && s.nrPriority == NrPriority::Performance) {
        // S11 walk rule (LadderHolds): at the half the running size is held (both ways); S10: a cost code that reaches nr.size's tier t
        // caps the top step at the data's level t. S11: the steps are the data's levels (NrSizeParse; unreadable = parse error)
        const bool nrHeld = LadderHolds(ord, run, "nr.size");
        std::vector<int> steps;
        if (const policy::Type* t = ord.types.find("nr.size")) for (const policy::Level& l : t->impls.front().levels) steps.push_back(NrSizeParse(l.native));
        if (nrHeld && run.nrRunningSize >= 0) r.nrDials.size = run.nrRunningSize;
        if (const int t = CostTier(ord, "nr.size", run.ladderUpCap); t > 0 && nrWorkMpxAt(steps[size_t(t)]) < nrWorkMpxAt(r.nrDials.size) - 1e-9) r.nrDials.size = steps[size_t(t)];
        const double presetMpx = nrWorkMpxAt(r.nrDials.size), runMpx = run.nrRunningSize >= 0 ? nrWorkMpxAt(run.nrRunningSize) : 0.0;
        auto add = [&](int z) { const double mpx = nrWorkMpxAt(z); p.nrSteps.push_back({ z, nrMsAt(mpx), runMpx > 0 && mpx > runMpx + 1e-9 }); };
        add(r.nrDials.size);
        for (int z : steps) if (!nrHeld && nrWorkMpxAt(z) < nrWorkMpxAt(p.nrSteps.back().size) - 1e-9 && nrWorkMpxAt(z) <= presetMpx) add(z);
    }
    // deband Auto never costs a frame generation step, beside the holds and Neural Rendering, unless the preset's start order (a16 #8)
    // protects the deband ahead of the multiplier
    if (debandAuto) {
        const int without = PlanFg<Tx>(p,nr).mult;
        p.debandMs = debandAutoMs;
        if (!StartsBefore(ord, "deband", "fg.multiplier") && PlanFg<Tx>(p,nr).mult < without) { deband = false; p.debandMs = 0; r.debandNote = L"off, it would cost a frame generation step"; }
    }
    r.deband = deband;
    const FgPick fg = PlanFg<Tx>(p,nr);
    r.nrCountedMs = nr ? p.nrMs : 0.0;
    if (p.nrStep > 0) {
        r.nrDials.size = p.nrSteps[p.nrStep].size;
        r.cleanNote += Tx::F(L"; work size {} to keep frame generation at {}x (NR priority: performance)", NrSizeLabel(r.nrDials.size), fg.mult);
    }
    r.multiplier = fg.mult; r.fgMethod = fg.row.stored; r.fgProvider = fg.row.provider; r.fgQuality = fg.q; r.stoppedAt = fg.stop; r.fgSearch = fg.at; r.everyRefresh = fg.every > 0;

    FillBudget<Tx>(p, r, fg.row);
    // P597 (B): the running tier kept only because rung 2 carries it: its true plan (the fit test with the fixed-refresh spare) misses
    if (r.multiplier >= 2 && Rung2Carries(run, r.fgMethod, r.fgQuality, r.multiplier)) {
        const double trueCost = p.rest(fg.row, r) + p.vsr(p.level) + p.guardMs();
        r.rung2Carried = trueCost + p.spare(r.multiplier) > r.budgetMs + TierHoldMs(run, r.fgMethod, r.fgQuality, r.multiplier);
        if (r.rung2Carried) r.qualityNote += Tx::F(L"; VFG {} per pair on demand (rung 2) instead of a {} graph", QualityName(r.fgMethod, r.fgQuality - 1), QualityName(r.fgMethod, r.fgQuality - 1));
    }
    // the preset's limits on what the plan found: the level and the deband of the plan made without them, so they take no part in the frame generation pick
    std::wstring levelHeld;
    if (const policy::Held h = p.held("upscale.level", s.sharper != kAuto); h.tier)
        if (const int l = policy::LevelAt(ord.types, "upscale.level", h.tier); p.level > l) { p.level = l; levelHeld = L" (" + HeldWhy(h) + L")"; }
    if (const policy::Held h = p.held("deband", s.deband != kAuto); h.tier && r.deband) { p.debandMs = 0; r.deband = false; r.debandNote = L"off (" + HeldWhy(h) + L")"; }
    if (srOn && !atOutput) r.sharperNote = rtxSr ? Tx::F(L"level {}{}, to {}x{}", p.level, levelHeld, upW, upH) : Tx::F(L"{} to {}x{}", UpscalerName(method, 0, r.animeModel), upW, upH);
    else if (srOn) r.sharperNote = Tx::F(L"artifact reduction level {}{}", p.level, levelHeld);
    else if (s.sharper != kAuto) r.sharperNote = s.sharper == kOff ? L"off" : L"off, artifact reduction needs RTX VSR";
    else if (scale > kEnlargeFrom) r.sharperNote = Tx::F(L"off, the video already fills the {}x{} screen", d.width, d.height);
    // artifact reduction of a low-bitrate picture already at the output size measured no closer to the original
    // than the picture as it is (-0.44 to +0.12 dB, RTX 5090, 2026-12-02): Auto leaves it off; the user's level applies
    else r.sharperNote = Tx::F(L"off, the video is already {}x{} ({}{})", src.w, src.h, rateNote, lowBitrate && rtxSr ? L"; artifact reduction measured no closer to the original" : L"");
    r.sr = srOn; r.srLevel = srOn ? p.level : 0; r.artifactReduction = srOn && atOutput;
    if (r.artifactReduction) r.srFamily = int(VsrStyle::Standard);
    r.outW = srOn && !atOutput ? upW : src.w; r.outH = srOn && !atOutput ? upH : src.h;
    r.predictedMs = p.rest(fg.row, r) + p.vsr(p.level);   // P820: of the plan that runs
    if (srOn && !atOutput) r.sharperNote += styleNote;
    if (!methodNote.empty()) r.sharperNote += methodNote;
    r.smootherNote = r.multiplier >= 2 ? Tx::F(L"{} {}x, {:.1f} fps{}", FgMethodLabel(r.fgMethod, g), r.multiplier, fps * r.multiplier,
                                                     r.qualityNote.empty() ? std::wstring() : L", " + r.qualityNote)
                                       : (s.smoother == kOff ? L"off" : L"off, " + r.stoppedAt);
    r.fgNote = r.multiplier >= 2 ? Tx::F(L"{} ({})", FgMethodLabel(r.fgMethod, g), QualityName(r.fgMethod, r.fgQuality)) : L"off";
    // the cut guard runs its scene score only, on every host: no optical flow (F04-20: motion.h's CutGuard row, NVIDIA flow
    // measured no held-cut gain)
    if (r.multiplier >= 2) r.predictedMs += p.guardMs();   // the guard's test always runs with frame generation
    if (const int b = s.smoother == kAuto ? p.built(fg.row, r.multiplier) : 0; b > r.multiplier) r.built = b;   // CAD-4c: part B only where the final method varies k live (outcome gate, built: the same rule as pass 0)
    if (most.tier && !most.note.empty()) r.stoppedAt = stored::Wide(most.note);
    if (d.battery && s.onBattery == BatteryMode::Light) r.batteryNote = L"on battery: light profile";
    if (fg.row.engine) r.fgRowMs = fg.every ? fg.row.cost.Pairs(fg.every) : fg.row.cost.At(r.multiplier);
    // --- HDR to SDR: decided for the multiplier in use (the filter applies it when the player connects)
    r.coreToneMap = p.coreTm(r.multiplier);
    if (!src.hdr) r.toneMapNote = L"";
    else if (d.hdr) r.toneMapNote = L"none, Windows HDR is on (HDR10 to the renderer)";
    else if (s.hdrToSdr != HdrToSdr::Auto) r.toneMapNote = r.coreToneMap ? L"PushMPC (your choice)" : L"the renderer (your choice)";
    else {
        const double core = c.coreTm4k * pixSrc * c.card, rend = c.rendererTm4k * pixFg * std::max(1, r.multiplier) * c.card;
        const int shown = std::max(1, r.multiplier);
        r.toneMapNote = r.coreToneMap ? Tx::F(L"PushMPC, {:.2f} ms per source frame (the renderer: {:.2f} ms for {} shown frames)", core, rend, shown)
                                      : Tx::F(L"the renderer, {:.2f} ms for {} shown frames (PushMPC: {:.2f} ms)", rend, shown, core);
    }
    return r;
}

// Auto's plan with what runs: the upscaler the user picked, or the best one of the policy data's upscale.method order that does not give way to a later one (GivesWay)
template <class Tx> inline Choice PlanBest(const LadderOrder& ord, const Settings& s, const Source& src, const Display& d, const Costs& costsIn, const Gpu& g, const Running& run)
{
    auto plan = [&](Upscaler u) { return PlanWith<Tx>(ord, s, src, d, costsIn, g, run, u); };
    const Upscaler usual = UpscalerThatRuns(g, s.upscaler);
    if (s.upscaler != Upscaler::Auto) return plan(usual);
    Choice best; const policy::OrderEntry* at = nullptr; Upscaler atV = Upscaler::Auto;   // a16: the kept one's entry (its fields) and value
    std::wstring why, animeWhy; int lost = 0;   // why a better one gave way; the multiplier a kept one costs
    for (const auto& [v, u] : AutoOrder<Upscaler>(ord.types, ord.policy, "upscale.method", settings::kWords_upscaler, OrderFacts(g, costsIn, std::nullopt, BatteryFact(d, s)))) {
        if (v != usual && !g.has(UpRowOf(v).cap)) continue;
        Choice c = plan(v);
        if (c.srMethod != v) continue;
        if (ChooseSharpness(s, c)) c.sharperNote += L", without sharpening";
        if (at && !GivesWay(StartsBefore(ord, "upscale.level", "fg.multiplier"), run, at->field("visuals"), best, c)) lost = std::max(lost, Reach(run, c));
        else {
            if (at) (atV == Upscaler::Anime ? animeWhy : why) += best.multiplier < c.multiplier
                ? Tx::F(L" ({} would cost frame generation: {}x instead of {}x)", UpRowOf(atV).name, best.multiplier, c.multiplier)
                : Tx::F(L" ({} beside {}x would take {:.1f} of {:.1f} ms)", UpRowOf(atV).name, best.multiplier, best.predictedMs, best.budgetMs);
            if (at) c.animeGaveWayAt = atV == Upscaler::Anime && best.multiplier < c.multiplier ? best.multiplier : best.animeGaveWayAt;
            best = std::move(c); at = u; atV = v;
        }
        if (!best.sr || u->field("levels")) break;
    }
    if (!at) { best = plan(usual); best.sharperNote += Tx::F(L" ({}'s upscaler order offers none this GPU runs)", stored::Wide(ord.policy.name)); return best; }
    if (!best.sr && atV != Upscaler::Anime) best.srMethod = usual;   // nothing to enlarge: the same plan with every one; a host that enlarges anyway runs the usual one
    if (!animeWhy.empty()) best.animeSrNote = L"candidate " + best.animeSrNote + animeWhy;
    best.sharperNote += why;
    if (lost > best.multiplier) (atV == Upscaler::Anime ? best.animeSrNote : best.sharperNote) += Tx::F(L"; frame generation {}x instead of {}x: {} keeps {}", best.multiplier, lost, stored::Wide(ord.policy.name), UpRowOf(atV).name);
    return best;
}

// The plan's intake, the one check of every method index that enters the plan: an FG method, asked or running, outside the method table kFgFacts
// (a store typed by hand: VFG-EMA = -1, the pmml engines' pin; a newer host's number) plans as Auto (running: none), named in the plan's note.
// The upscaler needs none: kUpRows is searched with a fallback row (UpRowOf), and Off pins the usual one
struct PlanIn { Settings s; Running run; std::wstring note; };
template <class Tx> inline PlanIn PlanIntake(const Settings& s, const Running& run)
{
    PlanIn in{ s, run, {} };
    const auto known = [](int m) { return m >= 0 && size_t(m) < std::size(kFgFacts); };
    if (!known(int(s.fgMethod))) { in.note = Tx::F(L"FG method {} not known: Auto; ", int(s.fgMethod)); in.s.fgMethod = FgMethod::Auto; }
    if (!known(run.fgRunningMethod)) { in.note += Tx::F(L"running FG method {} not known: none; ", run.fgRunningMethod); in.run.fgRunningMethod = 0; }
    return in;
}
// Auto's plan. What runs (its tier, the ladder's cost code and floor) makes a plan cheaper or steadier, so it never takes a multiplier away: where an earlier
// method or a better upscaler reaches 2x only thanks to it, the plan must reach what it would reach without it. ord: the policy it reads
template <class Tx = PlanText> inline Choice Decide(const LadderOrder& ord, const Settings& asked, const Source& src, const Display& d, const Costs& costsIn, const Gpu& g = {}, const Running& ran = {})
{
    const PlanIn in = PlanIntake<Tx>(asked, ran); const Settings& s = in.s; const Running& run = in.run;
    const auto noted = [&](Choice c) { c.smootherNote = in.note + c.smootherNote; return c; };
    Choice c = PlanBest<Tx>(ord, s, src, d, costsIn, g, run);
    // F04-19 / F04-17 / F04-18 ("pinned values win"; the frame rate is the last rung): a pin the plan does not deliver walks the policy data's down chain from the
    // running code itself (F04-30: an ask at a code plans at that code), a copy per code; the first whose final plan (battery clamp included) delivers it is taken; none: the plan at the running code (nothing shed)
    const bool pinned = s.smoother >= 2 || (s.smoother == kAuto && s.fgMethod != FgMethod::Auto); const auto honours = [&](const Choice& t) { return (s.fgMethod == FgMethod::Auto || t.fgMethod == s.fgMethod) && Reach(run, t) >= run.atLeast; };
    if (pinned && !honours(c))
        for (int k = run.ladderUpCap > 0 ? run.ladderUpCap : LadderDown(ord, 0); k > 0; k = LadderDown(ord, k)) { Running w = run; w.ladderUpCap = k; w.pinWalk = true; if (Choice t = PlanBest<Tx>(ord, s, src, d, costsIn, g, w); honours(t)) return noted(std::move(t)); }
    if (s.smoother != kAuto || !(run.fgRunningMethod || run.ladderUpCap || run.ladderFloor)) return noted(std::move(c));
    Running held = run, scratch; scratch.nrRunningSize = run.nrRunningSize;
    held.atLeast = PlanBest<Tx>(ord, s, src, d, costsIn, g, scratch).multiplier;
    if (c.multiplier >= held.atLeast) return noted(std::move(c));
    Choice more = PlanBest<Tx>(ord, s, src, d, costsIn, g, held);
    return noted(more.multiplier > c.multiplier ? std::move(more) : std::move(c));
}
// S11: the user's preset's built-in policy (the one enum lookup; DR-P1's policy handle replaces it)
template <class Tx = PlanText> inline Choice Decide(const Settings& s, const Source& src, const Display& d, const Costs& costsIn, const Gpu& g = {}, const Running& run = {})
{
    return Decide<Tx>(policy::OrderOf(s.preset), s, src, d, costsIn, g, run);
}
// S24 (P5): whether the user's preset arms Auto's anime upscaler on a drawn picture (the VLC bridge's pm_pc_anime_step), as numbers:
// gaveWayAt 0 = yes; else under the preset's order the anime upscaler gave way to a higher frame generation step (multiplier, with
// the upscaler kept; decide_text.h AnimeStepText words it). Any other decline (no model fits, DVD size, HDR, a pinned upscaler) is no
// give-way and is left to the caller's own rules
struct AnimeStep { int gaveWayAt = 0, multiplier = 1; Upscaler kept = Upscaler::Rtx; };
template <class Tx = PlanText> inline AnimeStep AnimeStepKept(const Settings& s, const Source& drawn, const Display& d, const Costs& c, const Gpu& g)
{
    const Choice own = Decide<Tx>(s, drawn, d, c, g);
    if (!own.animeGaveWayAt || own.srMethod == Upscaler::Anime) return {};
    return { own.animeGaveWayAt, own.multiplier, own.srMethod };
}

} // namespace pm
