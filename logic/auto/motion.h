// logic/auto/motion.h - the motion-provider rule (part of Decide): which optical flow serves this graph's motion consumers,
// and whether a frame generation method is active at all. Pure code (C++17): no OS, no GPU, no I/O.
// Rule, in this order: (1) serve the consumers in priority order (a consumer that accepts no provider still left is not
// served); (2) the best quality tier summed over the served consumers; then, in the TieBreak order (default, user 12-07
// 17:1x): (3) the consumer's own vendor (first served consumer in priority order that has one), (4) the lower measured
// cost (Estimate.hi, else ms; an unknown cost ranks after a known one); else FidelityFX, which opens no NVIDIA
// optical-flow session. TieBreak::CostFirst swaps (3) and (4) ("fastest at equal quality").
// Quality traits and the cost prior are DATA below, each with its source; a new gate changes the table, not the rule.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>
#include "costs.h"
#include "../../pushmpc/include/pushmpc/pushcore_abi.h"

namespace pm::motion {

// FG off is "no FG": an inactive method configures nothing (one rule for the core's fallback chain and every player).
inline uint32_t activeFg(uint32_t savedMethod, uint32_t multiplier) { return multiplier < 2 ? PUSHCORE_FG_NONE : savedMethod; }

// The engine's flow providers. There is no "none": with no consumer, FidelityFX is named, so no NVIDIA session opens.
enum class Provider : uint8_t { FidelityFx, Nvidia, Count };
enum class Consumer : uint8_t { TemporalSr, FgNvidiaFlow, FgFsr, FgXefg, FgFlow, CutGuard, NrTemporal, Count };

constexpr uint8_t kNo = 255;   // provider not acceptable to this consumer
constexpr Provider kNone = Provider::Count;   // no own vendor among the flow providers
// tier per provider (0 best); own = the consumer's vendor (the step-4 tie-break)
struct Trait { Consumer c; uint8_t tier[size_t(Provider::Count)]; Provider own; const char* source; };
// Priority = table order (first wins a conflict; today's write order: temporal SR after the FG method).
constexpr Trait kTraits[] = {
    { Consumer::TemporalSr,   { 0, kNo }, Provider::FidelityFx, "FSR / XeSS SR read FidelityFX flow (engine wiring; unmeasured)" },
    { Consumer::FgNvidiaFlow, { kNo, 0 }, Provider::Nvidia,     "NVOF FG is FSR FI on NVIDIA's flow by definition" },
    { Consumer::FgFsr,        { 0, kNo }, Provider::FidelityFx, "FSR FG on FidelityFX flow (engine wiring; unmeasured)" },
    { Consumer::FgXefg,       { 1, 0 },   kNone,                "XeFG: NVIDIA's refined flow where present (G10 wiring; unmeasured)" },
    { Consumer::FgFlow,       { 0, 0 },   Provider::Nvidia,     "DLSS-G / HelixSR FG estimate motion themselves: same picture on either flow (code note)" },
    { Consumer::CutGuard,     { kNo, 0 }, kNone,                "cut guard: FidelityFX flow added nothing (calibration round 4)" },
    { Consumer::NrTemporal,   { 0, 0 },   Provider::Nvidia,     "MP1 + MP1b 12-07: equal within the preregistered tolerances on 4K PQ anime + 1080p SDR live action, two cuts, FG off and VFG x2 originals (NVIDIA keeps slightly more flicker reduction)" },
};

// Cost prior per provider until the cost model learns flow live: M2b 12-07 [M], 4K PQ, NR temporal native, FG off, one run
// each: NVIDIA's OFA node 3.47 ms serial on the span (span 9.74 vs 6.03 ms); FidelityFX's flow inside 3D busy (6.04 vs 6.19).
// The pair is a DIFFERENCE: FidelityFX's own flow cost was not isolated (it sits inside 3D busy), so it is the 0 reference.
struct Cost { costs::Estimate at[size_t(Provider::Count)]; };
inline Cost m2bPrior()
{
    Cost c;
    c.at[size_t(Provider::FidelityFx)].ms = 0.0;  c.at[size_t(Provider::FidelityFx)].confidence = costs::Confidence::Measured;
    c.at[size_t(Provider::Nvidia)].ms = 3.47;     c.at[size_t(Provider::Nvidia)].confidence = costs::Confidence::Measured;
    return c;
}

struct Need { Consumer c; uint32_t w = 0, h = 0; };   // the extent this consumer works at; 0 = the engine's own
struct Caps { bool nvidiaFlow = false; };
struct Plan { Provider provider = Provider::FidelityFx; uint32_t w = 0, h = 0; uint32_t served = 0; };   // served: bit per Consumer
inline bool served(const Plan& p, Consumer c) { return (p.served >> unsigned(c)) & 1u; }

// The facts of one graph -> its motion consumers (FG methods that find motion themselves - VFG, PushFlow, AMD FRC, VPL - take none).
struct Facts { uint32_t fg = PUSHCORE_FG_NONE; bool temporalSr = false, nrTemporal = false, guardFlow = false; uint32_t nrW = 0, nrH = 0, guardW = 0, guardH = 0; };
inline std::vector<Need> needs(const Facts& f)
{
    std::vector<Need> n;
    if (f.temporalSr) n.push_back({ Consumer::TemporalSr });
    switch (f.fg) {
    case PUSHCORE_FG_DLSSG: case PUSHCORE_FG_HELIXFG: n.push_back({ Consumer::FgFlow }); break;
    case PUSHCORE_FG_XEFG: n.push_back({ Consumer::FgXefg }); break;
    case PUSHCORE_FG_NVOF: n.push_back({ Consumer::FgNvidiaFlow }); break;
    case PUSHCORE_FG_FSR: n.push_back({ Consumer::FgFsr }); break;
    default: break;
    }
    if (f.nrTemporal) n.push_back({ Consumer::NrTemporal, f.nrW, f.nrH });
    if (f.guardFlow) n.push_back({ Consumer::CutGuard, f.guardW, f.guardH });
    return n;
}

// Tie-break at equal quality (data; user 12-07 17:1x: the consumer's own vendor before measured cost; a later setting may
// choose "fastest at equal quality" = CostFirst)
enum class TieBreak { OwnVendorFirst, CostFirst };
constexpr TieBreak kTieBreak = TieBreak::OwnVendorFirst;

inline Plan decide(const std::vector<Need>& needs, Caps caps, const Cost& cost, TieBreak order = kTieBreak)
{
    bool cand[size_t(Provider::Count)] = { true, caps.nvidiaFlow };
    uint32_t servedMask = 0;
    for (const auto& t : kTraits) {   // (1) priority order
        bool asked = false;
        for (const auto& n : needs) asked = asked || n.c == t.c;
        if (!asked) continue;
        bool keep[size_t(Provider::Count)], any = false;
        for (size_t p = 0; p < size_t(Provider::Count); ++p) { keep[p] = cand[p] && t.tier[p] != kNo; any = any || keep[p]; }
        if (!any) continue;
        for (size_t p = 0; p < size_t(Provider::Count); ++p) cand[p] = keep[p];
        servedMask |= 1u << unsigned(t.c);
    }
    auto tiers = [&](size_t p) { int s = 0; for (const auto& t : kTraits) if ((servedMask >> unsigned(t.c)) & 1u) s += t.tier[p]; return s; };
    auto ms = [&](size_t p) { const auto& e = cost.at[p]; return std::isnan(e.hi) ? e.ms : e.hi; };
    size_t own = size_t(kNone);   // (4) the first served consumer's own vendor that is still a candidate
    for (const auto& t : kTraits)
        if (own == size_t(kNone) && ((servedMask >> unsigned(t.c)) & 1u) && t.own != kNone && cand[size_t(t.own)]) own = size_t(t.own);
    size_t best = size_t(Provider::FidelityFx);
    bool have = false;
    for (size_t p = 0; p < size_t(Provider::Count); ++p) {
        if (!cand[p]) continue;
        if (!have) { best = p; have = true; continue; }
        const int dt = tiers(p) - tiers(best);
        const double a = ms(p), b = ms(best);
        const bool cheaper = !std::isnan(a) && (std::isnan(b) || a < b);
        const bool sameCost = (std::isnan(a) && std::isnan(b)) || a == b;
        // (2) quality tier; then by `order` own vendor and cost; else FidelityFx (index 0) stays
        const bool ownP = p == own, ownB = best == own;
        if (dt != 0) { if (dt < 0) best = p; continue; }
        if (order == TieBreak::OwnVendorFirst && ownP != ownB) { if (ownP) best = p; continue; }
        if (cheaper || (sameCost && ownP && !ownB)) best = p;
    }
    Plan plan;
    plan.provider = servedMask ? Provider(best) : Provider::FidelityFx;
    plan.served = servedMask;
    bool engineOwn = false;
    for (const auto& n : needs)
        if ((servedMask >> unsigned(n.c)) & 1u) {
            engineOwn = engineOwn || n.w == 0;
            plan.w = std::max(plan.w, n.w); plan.h = std::max(plan.h, n.h);
        }
    if (engineOwn) plan.w = plan.h = 0;
    return plan;
}

}  // namespace pm::motion
