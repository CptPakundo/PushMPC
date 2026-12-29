// logic/auto/candidates.h - an engine row's several ways to run it (caps.h EngineRow.from: a network on a runtime, a tier, once or for each picture), each with what it
// costs here (RowCost; off: a first estimate). Each is a way of the one search (decide.h). Which is better is DATA: the "fg.candidate" rank row (policy.h RankRow: the
// "ranks" of the types data, schema/auto/types.json; a preset's own row wins), its classes tried in file order, the first whose "when" holds over the candidate's facts
// gives its rank (higher = better; equal = equal quality, so the cheapest that fits), the fewest pictures it runs at (minK) and its share of a source interval. Pure.
#pragma once
#include <algorithm>
#include <vector>
#include "caps.h"   // EngineRow, Candidate
#include "pick.h"   // Counts: what a first estimate counts for
#include "policy.h"
#include "row_cost.h"

namespace pm {

// the rank row of the user's preset (its own "fg.candidate" row, else the types data's)
inline const policy::RankRow* CandidateRanks(const policy::Policy& P) { return policy::rankRow(P, "fg.candidate"); }
// the first class of the rank row whose "when" holds (none: nullptr, the candidate is never taken)
inline const policy::RankClass* CandidateClass(const policy::RankRow* ranks, const Candidate& c)
{
    if (ranks) for (const policy::RankClass& e : ranks->classes) if (policy::meets(e.when, c.facts)) return &e;
    return nullptr;
}
// a cost of a host's engine at that many pictures, as the search takes it
inline pick::Ms EngineMs(const RowCost& c, int k) { return { c.At(k), c.off, false, c.cpu, c.off > 1.0 }; }
// the most pictures whose cost alone stays inside that many ms; 1: none
inline int MostWithin(const RowCost& c, int most, double ms)
{
    for (int k = most; k >= 2; --k) if (pick::Counts(EngineMs(c, k), k) <= ms) return k;
    return 1;
}

} // namespace pm
