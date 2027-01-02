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
// What a step of an engine of the host's takes for each picture it shows, the film's own as the made ones: enlarging it, showing an ordinary one in HDR, Colour vision assist over it (ms 0: it does not). off, guess, here: as PortableCosts' own (portable_costs.h).
// mayGo: it goes where not even the film's own pictures fit with it: what Auto chose, never what the user switched on, as the assist always is; Auto's enlarging also where the preset puts what the plan loses with it first; else it stays whatever it takes. spare: the share of the budget that has to
// stay free beside it: one that went comes back only so. processor: it is that one's time, whatever the engine runs on
struct ShownMs { double ms = 0, off = 1; bool guess = false, here = false, mayGo = false; double spare = 0; bool processor = false; };
// Those steps by name, and the plan's answer to each: whether it runs, whether the film keeps up (the user's own runs
// either way), and what the budget leaves it of each of so many pictures beside all else that does. They go from the engine to the plan and back as
// one thing: a further step is a member of the two, and a row of the list the plan adds up (decide.h)
struct ShownSteps { ShownMs enlarge{}, hdr{}, vision{}; };
struct ShownStep { bool on = false, fits = true; double leftMs = 0; int of = 1; };
struct ShownPlan { ShownStep enlarge{}, hdr{}, vision{}; };
template <class Fn> void EachStep(const ShownSteps& is, const ShownPlan& plan, Fn f) { f("enlarging", is.enlarge, plan.enlarge); f("HDR for", is.hdr, plan.hdr); f("Colour vision assist over", is.vision, plan.vision); }   // the words: "... each of them"
// one way to run an engine's row; facts: what the rank data reads (the adapter's: tier, once, ep); available: measured and passed; cost: on its resource
struct Candidate { std::map<std::string, std::string> facts; bool available = false; RowCost cost; };

} // namespace pm
