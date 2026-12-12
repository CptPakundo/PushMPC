// What a delivery-cap step keeps as it runs (a09): the cap lowers the multiplier alone, which the core applies live; the fields that path
// would rebuild for stay as they run. The three rules came word for word from the filter's Auto header. P = the core's settings.
#pragma once
#include <cstdint>
#include "../methods.h"                   // ChooseSharpness, CoreFgQuality, MethodOf
#include "../plan_types.h"                // Choice, LivePlanOf, PlanMult
#include "../../settings/core_wire.h"     // wire::Fill
#include "../../settings/same_graph.h"    // SameGraph
#include "ladder.h"                       // CapKeepCleared

namespace pm {

// P461: the delivery cap just tightened (none -> a cap, or a lower cap): that step changes the multiplier alone, which
// pushcore applies live (no swap); the frame generation quality and the VSR level stay as they run for that step, so a cap
// never turns into a seamless swap (run r11: 8x q0 -> 4x q1). A later decision may still change them on its own
inline bool CapJustTightened(int capNow, int capApplied) { return capNow > 0 && (capApplied <= 0 || capNow < capApplied); }
// P464: a cap step lowers the multiplier alone (pushcore's live path, liveMultiplierOk). At the lower multiplier Decide may
// also flip fields that path rebuilds for: the upscaler (Prefer smoothness: GivesWay takes the anime upscaler once
// the cap evens the two multipliers), the cut guard's optical flow (more room at a lower multiplier) and the hold flags
// (deferred since the last input change; the cap counts as one). They stay as they run for the step. P = PushCoreSettings.
// Returns what was kept: 1 the upscaler (method, anime model, style, level), 2 the cut guard, 4 the hold flags.
template <class P> inline unsigned CapStepKeepRunning(const P& cur, P& next)
{
    unsigned kept = 0;
    if (next.sr && cur.sr && (next.srMethod != cur.srMethod || next.animeSrModel != cur.animeSrModel || next.srFamily != cur.srFamily)) {
        next.srMethod = cur.srMethod; next.animeSrModel = cur.animeSrModel; next.srFamily = cur.srFamily; next.srQuality = cur.srQuality; kept |= 1u;
    }
    if (next.cutGuard != cur.cutGuard) { next.cutGuard = cur.cutGuard; kept |= 2u; }
    if (next.holdFlags != cur.holdFlags) { next.holdFlags = cur.holdFlags; kept |= 4u; }
    return kept;
}
// P464: while the cap whose step kept the running choice stays, a later decision at the same multiplier does not switch the
// upscaler to an anime model (animeMethod = PUSHCORE_SR_METHOD_PMML): heavier, and a rebuild; a lighter switch stays free
template <class P> inline bool CapHoldUpscaler(const P& cur, P& next, uint32_t animeMethod)
{
    if (!next.sr || !cur.sr || next.srMethod != animeMethod || (cur.srMethod == animeMethod && next.animeSrModel == cur.animeSrModel)) return false;
    next.srMethod = cur.srMethod; next.animeSrModel = cur.animeSrModel; next.srFamily = cur.srFamily; next.srQuality = cur.srQuality;
    return true;
}

// W3c-3: the user notices every on-screen frame-rate change, so the release at the cut changes only Neural Rendering: on a
// route switch (P583, multiplier only) while the switch-off is due, no raise rides it (a step-down still applies); a raise
// from the freed cost comes later through the paced measured-cost path
inline uint32_t NrDueRouteMultiplier(bool nrDue, uint32_t running, uint32_t planned) { return nrDue && planned > running ? running : planned; }

// R3: ONE keep step. A keep = the plan gives way to what runs, so that the tick's one reason changes one thing on screen. The kinds:
// CapHeld  while the cap whose step kept something stays: no switch to the anime upscaler, no FG quality / VSR level raise at the same
//          multiplier (P464 / P461: that would be the swap the cap step avoided; lowering for cost stays free). A cap that moved ends it.
// CapStep  the cap just tightened: the multiplier alone changes (live); quality, VSR level, upscaler, cut guard and holds stay (P461 / P464)
// Route    a route switch (P583) and NrOff, a released NR switch-off alone (W3c-2 / W3c-3: deferred holds do not ride it): GraphKeep's two rows
// The host gives the facts (the running choice read once per site, `due` = the kind's event of this tick), stores capKeepFor and writes the lines
enum class KeepKind : uint8_t { CapHeld, CapStep, Route, NrOff };
enum : unsigned { kKeptUpscaler = 1u, kKeptGuard = 2u, kKeptHolds = 4u, kKeptQuality = 8u, kKeptRaise = 16u, kKeptGraph = 32u };   // 1, 2, 4: CapStepKeepRunning's
template <class P> struct KeepFacts {
    const P& cur; const Choice& running; const Settings& s;   // the running graph, the running choice, the settings
    int cap = 0, capApplied = 0, capKeepFor = 0, liveMax = 0; uint32_t animeMethod = 0;
    bool due = false, nrDue = false;
};
template <class P> struct KeepOut {
    unsigned kept = 0; int capKeepFor = 0; bool cleared = false;   // what was kept (kKept bits); the cap the keep is armed for; a moved cap ended it
    P wanted{}; uint32_t mult = 0;                                 // for the lines: the plan before the keep; Route: the picked multiplier
};
// the running choice's upscaler part (method, anime model, style, level, notes) with its own sharpness, not the plan's upscaler's
template <class P> inline void KeepUpscaler(const KeepFacts<P>& f, P& next, Choice& c)
{
    c.srMethod = f.running.srMethod; c.animeModel = f.running.animeModel; c.srFamily = f.running.srFamily; c.srLevel = int(f.cur.srQuality);
    c.sharperNote = f.running.sharperNote; c.animeSrNote = f.running.animeSrNote; ChooseSharpness(f.s, c); wire::Fill(next, c.wire.v);
}
// The graph keeps as rows: the plan becomes the running graph (with its plan), the choice follows it; neither row sets the choice's cut guard
// mult      the plan's multiplier is re-decided and may ride (FG on both sides, one backend; W3c-3: no raise rides a due NR switch-off; CAD-3b8:
//           picked on the plans, the picked graph with its plan); the choice follows only when that leaves another graph than the plan's
// choiceSr  the choice's upscaler switch and FG method follow the running graph too;  nrOff  NR goes off with the keep (else only when due, W3c-2)
struct GraphKeep { bool mult, choiceSr, nrOff; };
inline constexpr GraphKeep kRouteKeep{ true, false, false }, kNrOffKeep{ false, true, true };
template <class P> inline void KeepGraph(const GraphKeep& r, const KeepFacts<P>& f, P& next, Choice& c, KeepOut<P>& o)
{
    const P& cur = f.cur;
    if (!f.due || (r.mult && (next.multiplier < 2 || cur.multiplier < 2 || next.fgBackend != cur.fgBackend))) return;
    P kept = cur;
    if (const uint32_t pn = PlanMult(next.multiplier, next.plan); r.mult && NrDueRouteMultiplier(f.nrDue, PlanMult(cur.multiplier, cur.plan), pn) == pn) { kept.multiplier = next.multiplier; kept.plan = next.plan; }
    if (!r.mult || !SameGraph(kept, next)) {
        o.kept = kKeptGraph; o.wanted = next; o.mult = kept.multiplier;
        KeepUpscaler(f, next, c);   // before c.sr below (its sharpness reads the plan's); what it fills in the plan goes with the plan, as before
        if (r.choiceSr) { c.sr = cur.sr != 0; c.fgMethod = MethodOf(cur.fgBackend); }
        c.fgQuality = CoreFgQuality(MethodOf(cur.fgBackend), cur); c.holdFlags = cur.holdFlags; LivePlanOf(kept, c, f.liveMax);   // CAD-3b8 / CAD-4d: the plan carried with the kept graph
    }
    if (r.nrOff || f.nrDue) { kept.nr = 0; c.nr = false; }
    next = kept;
}
template <class P> inline KeepOut<P> Keep(KeepKind kind, const KeepFacts<P>& f, P& next, Choice& c)
{
    const P& cur = f.cur;
    KeepOut<P> o; o.capKeepFor = f.capKeepFor;
    switch (kind) {
    case KeepKind::CapHeld: {
        if (CapKeepCleared(f.capKeepFor, f.cap)) { o.capKeepFor = 0; o.cleared = true; break; }
        const auto same = [&] { return f.capKeepFor && next.multiplier == cur.multiplier && next.fgBackend == cur.fgBackend && next.sr == cur.sr; };
        if (same() && CapHoldUpscaler(cur, next, f.animeMethod)) {
            KeepUpscaler(f, next, c);
            // the plan's FG quality was costed for the anime upscaler: it stays as it runs too (no new pairing of the two)
            next.vfgQuality = cur.vfgQuality; next.fgTier = cur.fgTier; next.fgLite = cur.fgLite;
            c.fgQuality = CoreFgQuality(c.fgMethod, cur);
            o.kept |= kKeptUpscaler;
        }
        if (same() && next.srMethod == cur.srMethod) {
            bool held = false;
            if (next.vfgQuality > cur.vfgQuality) { next.vfgQuality = cur.vfgQuality; held = true; }
            if (next.fgTier > cur.fgTier) { next.fgTier = cur.fgTier; held = true; }
            if (cur.fgLite && !next.fgLite) { next.fgLite = cur.fgLite; held = true; }
            if (next.sr && next.srQuality > cur.srQuality) { next.srQuality = cur.srQuality; c.srLevel = int(cur.srQuality); held = true; }
            if (held) { c.fgQuality = CoreFgQuality(c.fgMethod, next); o.kept |= kKeptRaise; }
        }
        break; }
    case KeepKind::CapStep: {
        if (!(CapJustTightened(f.cap, f.capApplied) && next.multiplier > 1 && next.multiplier < cur.multiplier && next.fgBackend == cur.fgBackend && next.sr == cur.sr)) break;
        LivePlanOf(next, c, f.liveMax);   // CAD-4d: the stepped graph keeps part B only while the running route varies k live
        o.wanted = next;
        if (next.vfgQuality != cur.vfgQuality || next.fgTier != cur.fgTier || next.fgLite != cur.fgLite || (next.sr && next.srQuality != cur.srQuality)) {
            next.vfgQuality = cur.vfgQuality; next.fgTier = cur.fgTier; next.fgLite = cur.fgLite;
            if (next.sr) { next.srQuality = cur.srQuality; c.srLevel = int(cur.srQuality); }
            c.fgQuality = CoreFgQuality(c.fgMethod, cur);
            o.kept |= kKeptQuality;
        }
        const unsigned kept = CapStepKeepRunning(cur, next);
        if (kept & kKeptUpscaler) KeepUpscaler(f, next, c);
        if (kept & kKeptGuard) c.guardFlow = (cur.cutGuard & 2u) != 0;
        if (kept & kKeptHolds) c.holdFlags = cur.holdFlags;
        o.kept |= kept;
        if (o.kept) o.capKeepFor = f.cap;
        break; }
    case KeepKind::Route: KeepGraph(kRouteKeep, f, next, c, o); break;
    case KeepKind::NrOff: KeepGraph(kNrOffKeep, f, next, c, o); break;
    }
    return o;
}

}  // namespace pm
