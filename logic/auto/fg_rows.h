// logic/auto/fg_rows.h - the frame generation plan's rows (f03, design C): one row per fg.method provider of the types data
// (schema/auto/types.json "impls"), in Auto's order under the facts (the policy data's "orders"), with the facts the plan reads.
// A row of a stored method carries that FgMethod: pushcore's number (CoreFg) and its costs read it; a row the host's engine offers
// (Gpu.engineRows) carries its own measured cost. Pure.
#pragma once
#include <optional>
#include <string>
#include <vector>
#include "methods.h"   // NativeWord, the method tables the facts come from

namespace pm {

// provider: the row's identity (Choice.fgProvider); stored: its stored method (Auto = none: an engine row, never planned by the
// stored tables). available / reason: the GPU and the loaded core run it, else why not; max: the most it makes on this GPU;
// liveMax: the most it varies live (LiveCeiling); tiers: its qualities under the user's FG quality; cost: an engine row's measured
// cost and resource (a stored row's cost is FgCost of its method under the key FgKeyOf: an engine row has no learned key); autoMax,
// anyPhase: an engine row's (EngineRow)
// givesWay, staysAt2x: its order entry's fields (methods.h OrderFacts)
// engine: the row is the host's engine row (its cost and max are the host's, even where a stored method names it)
struct FgRow { std::string provider; FgMethod stored = FgMethod::Auto; bool available = false; std::wstring reason; int max = 1, liveMax = 0; Tiers tiers{ 0, -1, -1 }; RowCost cost; int autoMax = 0; bool anyPhase = false; bool engine = false; bool givesWay = false, staysAt2x = false; };
// the facts of a row of a stored method, from today's tables; a row with no stored method keeps none (unavailable, no reason)
inline FgRow FgRowOn(FgRow r, const Gpu& g, FgQuality q)
{
    if (r.stored == FgMethod::Auto) return r;
    r.available = g.has(CapOf(r.stored)); r.reason = r.available ? std::wstring() : g.reason[CapOf(r.stored)];
    r.max = MaxMultiplier(r.stored, g); r.liveMax = LiveCeiling(r.stored, g); r.tiers = TiersOf(r.stored, q, g);
    return r;
}
// the one provider walk: an impl's row = the row the host's engine offers for that provider (keeping the stored method its native
// word names, so a pinned method finds it), else the stored method's row, else none (a provider with neither stays out)
inline std::optional<FgRow> RowOf(const policy::Impl& i, const Gpu& g, FgQuality q)
{
    const settings::Word* w = NativeWord(i, settings::kWords_fgMethod);
    for (const EngineRow& e : g.engineRows)
        if (e.provider == i.provider) return FgRow{ e.provider, w ? FgMethod(int(w->v)) : FgMethod::Auto, true, {}, e.max, e.liveMax, { 0, -1, -1 }, e.cost, e.autoMax, e.anyPhase, true };
    if (w) return FgRowOn({ i.provider, FgMethod(int(w->v)) }, g, q);
    return std::nullopt;
}
// the row of a stored method: its provider is the impl whose native word names it (none: an empty provider)
inline FgRow FgRowOf(const policy::Types& T, FgMethod m, const Gpu& g, FgQuality q)
{
    if (const policy::Type* t = T.find("fg.method"))
        for (const policy::Impl& i : t->impls) if (auto r = RowOf(i, g, q); r && r->stored == m) return std::move(*r);
    return FgRowOn({ std::string(), m }, g, q);
}
// Auto's rows under the facts, in the order's sequence (the policy data's "orders"): each provider with a row (RowOf)
inline std::vector<FgRow> FgRows(const policy::Types& T, const policy::Policy& P, const policy::Facts& f, const Gpu& g, FgQuality q)
{
    std::vector<FgRow> out;
    for (const auto& [i, e] : OrderImpls(T, P, "fg.method", f)) if (auto r = RowOf(*i, g, q)) { r->givesWay = e->field("givesWay") != 0; r->staysAt2x = e->field("staysAt2x") != 0; out.push_back(std::move(*r)); }
    return out;
}

} // namespace pm
