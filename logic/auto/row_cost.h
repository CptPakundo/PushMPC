// logic/auto/row_cost.h - the cost a host measured for its own engine's frame generation (f03), linear in the multiplier k (one pair,
// each generated frame, each shown frame), and the resource it loads (cpu: CPU time, else GPU time; each resource has its own budget).
// Its own header so an engine host reads the plan's cost shape without the pushcore ABI (caps.h includes it). Pure.
#pragma once
#include <algorithm>
#include <map>
#include <string>

namespace pm {

// Pairs(n): one pair and its n - 1 generated frames without the shown-frame term (every refresh its own frame: n per source frame); perFrame4kMs:
// the part of a generated frame paid per output pixel, at 4K; On(pix4k): the cost at an output of that size (its pixels / 4K), which the plan asks for;
// off: how many times it may be off where it is a first estimate (first_costs.json), 1 = measured here
struct RowCost { double pairMs = 0, perFrameMs = 0, perShownMs = 0; bool cpu = false; double perFrame4kMs = 0, off = 1; RowCost On(double pix4k) const { RowCost r = *this; r.perFrameMs += perFrame4kMs * pix4k; r.perFrame4kMs = 0; return r; }
                 double Pairs(int n) const { return pairMs + std::max(0, n - 1) * perFrameMs; } double At(int k) const { return k <= 1 ? 0.0 : Pairs(k) + k * perShownMs; } };
// one way to run an engine's row; facts: what the rank data reads (the adapter's: tier, once, ep); available: measured and passed; cost: on its resource
struct Candidate { std::map<std::string, std::string> facts; bool available = false; RowCost cost; };

} // namespace pm
