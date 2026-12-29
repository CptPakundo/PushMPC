// What a delivery-cap step keeps as it runs (a09): the cap lowers the multiplier alone, which the core applies live; the fields that path
// would rebuild for stay as they run. The rules came word for word from the filter's Auto header. P = the core's settings.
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

// W3c-3: the user notices every on-screen frame-rate change, so the release at the cut changes only Neural Rendering: on a
// route switch (P583, multiplier only) while the switch-off is due, no raise rides it (a step-down still applies); a raise
// from the freed cost comes later through the paced measured-cost path
inline uint32_t NrDueRouteMultiplier(bool nrDue, uint32_t running, uint32_t planned) { return nrDue && planned > running ? running : planned; }

// R3: ONE keep step (pm::Keep), every keep a data row. A keep = the plan gives way to what runs, so that the tick's one reason changes one
// thing on screen. The host gives the facts (the running choice read once per site, `due` = a graph row's event of this tick), stores
// capKeepFor and writes the lines
enum : unsigned { kKeptUpscaler = 1u, kKeptGuard = 2u, kKeptHolds = 4u, kKeptQuality = 8u, kKeptRaise = 16u, kKeptGraph = 32u };
template <class P> struct KeepFacts {
    const P& cur; const Choice& running; const Settings& s;   // the running graph, the running choice, the settings
    int cap = 0, capApplied = 0, capKeepFor = 0, liveMax = 0; uint32_t animeMethod = 0;
    bool due = false, nrDue = false;
    bool lost = false;                                        // the running upscaler is struck: no keep holds it
};
template <class P> struct KeepOut {
    unsigned kept = 0; int capKeepFor = 0; bool cleared = false;   // what was kept (kKept bits); the cap the keep is armed for; a moved cap ended it
    P wanted{}; uint32_t mult = 0;                                 // for the lines: the plan before the keep; a graph row: the picked multiplier
};
// the running choice's upscaler part (method, anime model, style, level, notes) with its own sharpness, not the plan's upscaler's
template <class P> inline void KeepUpscaler(const KeepFacts<P>& f, P& next, Choice& c)
{
    c.srMethod = f.running.srMethod; c.animeModel = f.running.animeModel; c.srFamily = f.running.srFamily; c.srLevel = int(f.cur.srQuality);
    c.sharperNote = f.running.sharperNote; c.animeSrNote = f.running.animeSrNote; ChooseSharpness(f.s, c); wire::Fill(next, c.wire.v);
}
// The cap keeps as rows (P461 / P464): field groups of the plan stay as they run; both rules are judged on the plan as Decide gave it
// armed       a keep is armed for this cap and the multiplier stays (a cap that moved ends the keep). Else the row's event is the cap that
//             just tightened;  lower  the plan's multiplier is lower: the multiplier alone changes, live (pushcore's liveMultiplierOk)
// anySr       any upscaler switch stays (method, anime model, style, with the level). Else only one to the anime upscaler: heavier, and a
//             rebuild; a lighter switch stays free
// anyQuality  any FG quality / VSR level change stays. Else only a raise on the same upscaler method: that would be the swap the cap step
//             avoided; lowering for cost stays free
// drag        the FG quality stays with a kept upscaler, with no bit of its own (the plan's was costed for the anime upscaler: no new
//             pairing of the two); it replaces the quality rule
// guard, holds  the cut guard setting (from the running graph) and the hold flags (deferred since the last
//             input change; the cap counts as one) stay;  bit  what a kept quality reports. What a row keeps arms the keep for the cap
struct CapKeep { bool armed, lower, anySr, anyQuality, drag, guard, holds; unsigned bit; };
inline constexpr CapKeep kCapHeld{ true, false, false, false, true, false, false, kKeptRaise }, kCapStep{ false, true, true, true, false, true, true, kKeptQuality };
template <class P> inline KeepOut<P> Keep(const CapKeep& r, const KeepFacts<P>& f, P& next, Choice& c)
{
    const P& cur = f.cur;
    KeepOut<P> o; o.capKeepFor = CapKeepCleared(f.capKeepFor, f.cap) ? 0 : f.capKeepFor;
    if ((r.armed ? o.capKeepFor != 0 : CapJustTightened(f.cap, f.capApplied)) && (r.lower ? next.multiplier > 1 && next.multiplier < cur.multiplier : next.multiplier == cur.multiplier)
        && next.fgBackend == cur.fgBackend && next.sr == cur.sr) {
        if (r.lower) LivePlanOf(next, c, f.liveMax);   // CAD-4d: the stepped graph keeps part B only while the running route varies k live
        o.wanted = next;
        const bool model = next.srMethod != cur.srMethod || next.animeSrModel != cur.animeSrModel;
        const bool sr = next.sr && cur.sr && !f.lost && (r.anySr ? model || next.srFamily != cur.srFamily : model && next.srMethod == f.animeMethod);
        if (!(sr && r.drag) && (r.anyQuality || next.srMethod == cur.srMethod)) {
            const auto stays = [&](uint32_t plan, uint32_t runs, bool raise) { return plan != runs && (r.anyQuality || raise); };
            const bool q = stays(next.vfgQuality, cur.vfgQuality, next.vfgQuality > cur.vfgQuality), t = stays(next.fgTier, cur.fgTier, next.fgTier > cur.fgTier),
                       l = stays(next.fgLite, cur.fgLite, cur.fgLite && !next.fgLite), v = next.sr && !f.lost && stays(next.srQuality, cur.srQuality, next.srQuality > cur.srQuality);
            if (q) next.vfgQuality = cur.vfgQuality;
            if (t) next.fgTier = cur.fgTier;
            if (l) next.fgLite = cur.fgLite;
            if (v) next.srQuality = cur.srQuality;
            if (q || t || l || v) {
                if (v || (r.anyQuality && next.sr)) c.srLevel = int(next.srQuality);
                c.fgQuality = CoreFgQuality(c.fgMethod, next); o.kept |= r.bit;
            }
        }
        if (sr) { next.srMethod = cur.srMethod; next.animeSrModel = cur.animeSrModel; next.srFamily = cur.srFamily; next.srQuality = cur.srQuality; o.kept |= kKeptUpscaler; }
        if (r.guard && next.cutGuard != cur.cutGuard) { next.cutGuard = cur.cutGuard; o.kept |= kKeptGuard; }
        if (r.holds && next.holdFlags != cur.holdFlags) { next.holdFlags = cur.holdFlags; o.kept |= kKeptHolds; }
        if (sr) KeepUpscaler(f, next, c);
        if (sr && r.drag) { next.vfgQuality = cur.vfgQuality; next.fgTier = cur.fgTier; next.fgLite = cur.fgLite; c.fgQuality = CoreFgQuality(c.fgMethod, cur); }
        if (o.kept & kKeptHolds) c.holdFlags = cur.holdFlags;
        if (o.kept) o.capKeepFor = f.cap;
    }
    o.cleared = f.capKeepFor && !o.capKeepFor;
    return o;
}
// The graph keeps as rows: the plan becomes the running graph (with its plan), the choice follows it
// mult      a route switch (P583): the plan's multiplier is re-decided and may ride (FG on both sides, one backend; W3c-3: no raise rides a due
//           NR switch-off; CAD-3b8: picked on the plans, the picked graph with its plan); the choice follows only when that leaves another
//           graph than the plan's
// choiceSr  the choice's upscaler switch and FG method follow the running graph too;  nrOff  NR goes off with the keep (else only when due,
//           W3c-2 / W3c-3: deferred holds do not ride it)
struct GraphKeep { bool mult, choiceSr, nrOff; };
inline constexpr GraphKeep kRouteKeep{ true, false, false }, kNrOffKeep{ false, true, true };
template <class P> inline KeepOut<P> Keep(const GraphKeep& r, const KeepFacts<P>& f, P& next, Choice& c)
{
    const P& cur = f.cur;
    KeepOut<P> o; o.capKeepFor = f.capKeepFor;
    if (!f.due || (r.mult && (next.multiplier < 2 || cur.multiplier < 2 || next.fgBackend != cur.fgBackend))) return o;
    P kept = cur;
    if (const uint32_t pn = PlanMult(next.multiplier, next.plan); r.mult && NrDueRouteMultiplier(f.nrDue, PlanMult(cur.multiplier, cur.plan), pn) == pn) { kept.multiplier = next.multiplier; kept.plan = next.plan; }
    if (!r.mult || !SameGraph(kept, next)) {
        o.kept = kKeptGraph; o.wanted = next; o.mult = kept.multiplier;
        KeepUpscaler(f, next, c);   // before c.sr below (its sharpness reads the plan's); what it fills in the plan goes with the plan, as before
        if (r.choiceSr) { c.sr = cur.sr != 0; c.fgMethod = MethodOf(cur.fgBackend); c.fgProvider = f.running.fgProvider; }   // the running graph's provider: its choice's (KeepFacts.running)
        c.fgQuality = CoreFgQuality(MethodOf(cur.fgBackend), cur); c.holdFlags = cur.holdFlags; LivePlanOf(kept, c, f.liveMax);   // CAD-3b8 / CAD-4d: the plan carried with the kept graph
    }
    if (r.nrOff || f.nrDue) { kept.nr = 0; c.nr = false; }
    next = kept;
    return o;
}
// P258 / P260 (lifted from the tick): a plan that differs from the running graph in the hold flags alone (no input change) goes
// through the seamless swap when one can be tried (swapOk); else the holds are kept as they run until a rebuild for another reason
struct HoldsKeepOut { bool swap = false, kept = false; uint32_t wanted = 0; };
template <class P> inline HoldsKeepOut HoldsKeep(const P& cur, P& next, bool inputs, bool swapOk)
{
    if (inputs || !HoldsOnlyRebuild(cur, next)) return {};
    const HoldsKeepOut o{ swapOk, !swapOk, next.holdFlags };
    if (o.kept) next.holdFlags = cur.holdFlags;
    return o;
}
template <class P, class F> inline void KeepRunningHolds(P& pending, P& applied, decltype(P::holdFlags) running, F& refused) { pending.holdFlags = running; applied.holdFlags = running; refused = true; }   // E04-14: a refused holds-only swap: the holds back to the running graph's and the refusal, one write (the host's one Auto-lock hold)

}  // namespace pm
