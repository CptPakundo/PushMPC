// logic/auto/candidates.h - an engine row's several measured candidates (f07): one provider, many ways to run it (EP x tier x variant x
// flow once), each with its measured cost in the plan's cost shape (RowCost). Which is better is DATA: the "fg.candidate" rank row
// (policy.h RankRow: the "ranks" of the types data, schema/auto/types.json; a preset's own row wins), its classes tried in file order,
// the first whose "when" holds over the candidate's facts gives its rank (higher = better; equal = equal quality, so the cheapest that
// fits) and minK (the least multiplier it may run at); the pick may take the row's share of a source interval, never more than the plan's. Pure.
#pragma once
#include <algorithm>
#include <limits>
#include <map>
#include <string>
#include <vector>
#include "caps.h"   // EngineRow, Candidate
#include "policy.h"
#include "row_cost.h"

namespace pm {

// the pick and the way back: index = the candidate taken (the caller's own row: EP, tier, variant, flow once), k its multiplier
struct CandidatePick { bool ok = false; int index = -1, k = 1; double costMs = 0, budgetMs = 0; };
// an ML engine's probe rows (pmml::ProbeResult: candidate tier / flowOnce / backend.ep, ok, packMs / netMs / synthMs, medians) as
// candidates: per t one pack per pair, the network and the synthesis per generated frame; flow once the network once per pair
template <class Probe> inline std::vector<Candidate> CandidatesOf(const std::vector<Probe>& rows)
{
    std::vector<Candidate> out;
    for (const Probe& r : rows) {
        const auto& c = r.candidate;
        out.push_back({ { { "tier", c.tier }, { "once", c.flowOnce ? "true" : "false" }, { "ep", c.backend.ep } }, r.ok,
                        c.flowOnce ? RowCost{ r.packMs + r.netMs, r.synthMs } : RowCost{ r.packMs, r.netMs + r.synthMs } });
    }
    return out;
}
// the rank row of the user's preset (its own "fg.candidate" row, else the types data's)
inline const policy::RankRow* CandidateRanks(const policy::Policy& P) { return policy::rankRow(P, "fg.candidate"); }
// the first class of the rank row whose "when" holds (none: nullptr, the candidate is never taken)
inline const policy::RankClass* CandidateClass(const policy::RankRow* ranks, const Candidate& c)
{
    if (ranks) for (const policy::RankClass& e : ranks->classes) if (policy::meets(e.when, c.facts)) return &e;
    return nullptr;
}
// the best candidate for wantK, stepping down to 2 when nothing fits: the highest rank whose cost at k fits the smaller of the preset's
// share (Num::Share) and its rank row's, of the source interval (share false: no budget, the best-ranked that runs at wantK); at an equal
// rank the strictly cheaper (the earlier on a tie)
inline CandidatePick PickCandidate(const std::vector<Candidate>& cands, const policy::Policy& P, double sourceFps, int wantK, bool share = true)
{
    CandidatePick p; const policy::RankRow* ranks = CandidateRanks(P);
    p.budgetMs = !share ? std::numeric_limits<double>::infinity() : sourceFps > 0 && ranks ? std::min(ranks->share, policy::NumberOf(P, policy::Num::Share)) * 1000.0 / sourceFps : 0;
    for (int m = std::max(2, wantK); m >= 2; --m) {
        const policy::RankClass* best = nullptr;
        for (size_t i = 0; i < cands.size(); ++i) {
            const policy::RankClass* e = CandidateClass(ranks, cands[i]);
            if (!cands[i].available || !e || m < e->minK || cands[i].cost.At(m) > p.budgetMs) continue;
            if (!best || e->rank > best->rank || (e->rank == best->rank && cands[i].cost.At(m) < p.costMs)) { best = e; p.index = int(i); p.costMs = cands[i].cost.At(m); }
        }
        if (best) { p.ok = true; p.k = m; return p; }
    }
    return p;
}
// f04: the host's engine rows (caps.h EngineRow) at the plan's output size (pix4k: its pixels / 4K). A row with candidates: its cost the
// picked one's, autoMax the most the share lets Auto take (the pick, stepping down; 1 when none fits: a pin still runs, at the best-ranked
// that runs); no row when no candidate runs
inline std::vector<EngineRow> EngineRowsOn(const std::vector<EngineRow>& rows, const policy::Policy& P, double sourceFps, double pix4k)
{
    std::vector<EngineRow> out;
    for (EngineRow r : rows) {
        for (Candidate& c : r.from) c.cost = c.cost.On(pix4k);
        if (!r.from.empty()) {
            const CandidatePick a = PickCandidate(r.from, P, sourceFps, r.max), p = a.ok ? a : PickCandidate(r.from, P, sourceFps, r.max, false);
            if (!p.ok) continue;
            r.cost = r.from[size_t(p.index)].cost; r.autoMax = a.ok ? a.k : 1;
        }
        out.push_back(std::move(r));
    }
    return out;
}

} // namespace pm
