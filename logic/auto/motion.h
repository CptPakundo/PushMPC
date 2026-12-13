// logic/auto/motion.h - the motion-provider rule (part of Decide): which optical flow serves this graph's motion consumers,
// and whether a frame generation method is active at all. Pure code (C++17): no OS, no GPU, no I/O.
// Rule, in this order: (1) serve the consumers in priority order (a consumer that accepts no provider still left is not
// served); (2) the best quality tier summed over the served consumers; then, in the TieBreak order (default, user 12-07
// 17:1x): (3) the consumer's own vendor (first served consumer in priority order that has one), (4) the lower measured
// cost (Estimate.hi, else ms; an unknown cost ranks after a known one); else FidelityFX, which opens no NVIDIA
// optical-flow session. TieBreak::CostFirst swaps (3) and (4) ("fastest at equal quality"). A provider the user pinned
// ('Motion source' NVIDIA / AMD; "pinned values win", orchestrator 12-07) wins ahead of (2)-(4) when it survives (1);
// else the normal result, and Plan names the served consumers that refused it.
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
    { Consumer::FgFsr,        { 1, 0 },   Provider::FidelityFx, "MOT-F2 12-07: FSR 3.1 FI on NVIDIA flow was the better arm on both clips (4K PQ anime + 1080p live action: fewer garbage blocks, higher PSNR, lower GMSD; critic-confirmed); FidelityFX flow next" },
    { Consumer::FgXefg,       { 1, 0 },   kNone,                "XeFG: NVIDIA's refined flow where present (G10 wiring; unmeasured)" },
    { Consumer::FgFlow,       { 0, 0 },   Provider::Nvidia,     "DLSS-G / HelixSR FG estimate motion themselves: same picture on either flow (code note)" },
    { Consumer::CutGuard,     { kNo, 0 }, kNone,                "cut guard: NVIDIA flow: no held-cut gain measured (G1 12-07: 1080p live action, VFG x2, 2 cuts, outputs byte-identical to flow-less; round 4 11-23: same cuts held either way), one flash false hold removed by its forward-backward veto (round 4, not re-tested); FidelityFX flow: not scored by the guard (G1: identical to flow-less; round 4: zero vectors at large changes)" },
    { Consumer::NrTemporal,   { 0, 0 },   Provider::Nvidia,     "MP1 + MP1b 12-07: equal within the preregistered tolerances on 4K PQ anime + 1080p SDR live action, two cuts, FG off and VFG x2 originals (NVIDIA keeps slightly more flicker reduction)" },
};

// Cost prior per provider until the cost model learns flow live: M2b 12-07 [M], 4K PQ, NR temporal native, FG off, one run
// each: NVIDIA's OFA node 3.47 ms serial on the span (span 9.74 vs 6.03 ms); FidelityFX's flow inside 3D busy (6.04 vs 6.19).
// The pair is a DIFFERENCE: FidelityFX's own flow cost was not isolated (it sits inside 3D busy), so it is the 0 reference.
struct Cost { costs::Estimate at[size_t(Provider::Count)]; };
constexpr double kM2bNvidiaFlowMs = 3.47;   // M2b above: the OFA node, serial on the span
inline Cost m2bPrior()
{
    Cost c;
    c.at[size_t(Provider::FidelityFx)].ms = 0.0;  c.at[size_t(Provider::FidelityFx)].confidence = costs::Confidence::Measured;
    c.at[size_t(Provider::Nvidia)].ms = kM2bNvidiaFlowMs;     c.at[size_t(Provider::Nvidia)].confidence = costs::Confidence::Measured;
    return c;
}

struct Need { Consumer c; uint32_t w = 0, h = 0; };   // the extent this consumer works at; 0 = the engine's own
struct Caps { bool nvidiaFlow = false; };
// served / pinRefused: bit per Consumer; pinned: the user's pin is the provider. Pin asked, not pinned, refused 0, served != 0:
// the hardware lacks the pinned flow.
struct Plan { Provider provider = Provider::FidelityFx; uint32_t w = 0, h = 0; uint32_t served = 0, pinRefused = 0; bool pinned = false; };
inline bool served(const Plan& p, Consumer c) { return (p.served >> unsigned(c)) & 1u; }

// Per FG method (data): the motion consumer it adds (Count = none: VFG, PushFlow, AMD FRC, VPL find motion themselves) and
// whether the cut guard reads flow beside it. Engine facts (EnhanceGraph guardFlow_ needs the graph's FG; the guard is ours
// where the FG holds at cuts, VFG's own on NVIDIA's VFG (cutSource), NR's only beside a present-sink FG).
enum class GuardFlow : uint8_t { Never, Always, WithNr };
struct FgTrait { uint32_t fg; Consumer c; GuardFlow guard; const char* source; };
constexpr FgTrait kFg[] = {
    { PUSHCORE_FG_VFG,      Consumer::Count,        GuardFlow::Always, "VFG's own cut guard reads it (G1 12-07: NVIDIA session, flow on 361 of 363 pairs)" },
    { PUSHCORE_FG_DLSSG,    Consumer::FgFlow,       GuardFlow::Always, "our guard holds this FG at cuts" },
    { PUSHCORE_FG_PUSHFLOW, Consumer::Count,        GuardFlow::Always, "our guard holds this FG at cuts" },
    { PUSHCORE_FG_FSR,      Consumer::FgFsr,        GuardFlow::Always, "our guard holds this FG at cuts" },
    { PUSHCORE_FG_AMDFRC,   Consumer::Count,        GuardFlow::Always, "our guard holds this FG at cuts" },
    { PUSHCORE_FG_NVOF,     Consumer::FgNvidiaFlow, GuardFlow::Always, "our guard holds this FG at cuts" },
    { PUSHCORE_FG_XEFG,     Consumer::FgXefg,       GuardFlow::WithNr, "present-sink FG: no FG hold; the guard runs only as NR's (engine code; unmeasured)" },
    { PUSHCORE_FG_VPL,      Consumer::Count,        GuardFlow::Never,  "the graph runs at 1x: no in-graph FG" },
    { PUSHCORE_FG_HELIXFG,  Consumer::FgFlow,       GuardFlow::Always, "our guard holds this FG at cuts" },
};   // any other method (FG off = none): no consumer, no guard flow
inline FgTrait fgTrait(uint32_t fg) { for (const auto& t : kFg) if (t.fg == fg) return t; return { fg, Consumer::Count, GuardFlow::Never, "" }; }

// The facts of one graph -> its motion consumers. guardFlow = the guard's flow is WANTED (setting); the table says if it is read.
struct Facts { uint32_t fg = PUSHCORE_FG_NONE; bool temporalSr = false, nrTemporal = false, nr = false, guardFlow = false; uint32_t nrW = 0, nrH = 0, guardW = 0, guardH = 0; };
inline std::vector<Need> needs(const Facts& f)
{
    std::vector<Need> n;
    const FgTrait m = fgTrait(f.fg);
    if (f.temporalSr) n.push_back({ Consumer::TemporalSr });
    if (m.c != Consumer::Count) n.push_back({ m.c });
    if (f.nrTemporal) n.push_back({ Consumer::NrTemporal, f.nrW, f.nrH });
    if (f.guardFlow && (m.guard == GuardFlow::Always || (m.guard == GuardFlow::WithNr && f.nr))) n.push_back({ Consumer::CutGuard, f.guardW, f.guardH });
    return n;
}

// Who is charged the optical flow's work per source frame (CM2 sitting 2 [M]: for DLSS-G, FSR FG and NVOF the flow is real GPU
// work that no consumer was charged): the FG method when its consumer is served, else temporal SR, else temporal NR, else no one.
// Flow shared by several consumers counts once, in FG. The cut guard alone charges no one (unmeasured: CM2 did not separate it).
enum class FlowGroup : uint8_t { None, Fg, Sr, Nr };
inline FlowGroup flowGroup(const Plan& plan, uint32_t runFg)
{
    if (served(plan, fgTrait(runFg).c)) return FlowGroup::Fg;
    if (served(plan, Consumer::TemporalSr)) return FlowGroup::Sr;
    return served(plan, Consumer::NrTemporal) ? FlowGroup::Nr : FlowGroup::None;
}

// Tie-break at equal quality (data; user 12-07 17:1x: the consumer's own vendor before measured cost; a later setting may
// choose "fastest at equal quality" = CostFirst)
enum class TieBreak { OwnVendorFirst, CostFirst };
constexpr TieBreak kTieBreak = TieBreak::OwnVendorFirst;

// The 'Motion source' setting (choice type motion.source in schema/auto/types.json; this rule stays its one home):
// Same vendor (default) and Fastest at equal quality pick the tie-break; NVIDIA / AMD name a provider the user pinned.
enum class Source : uint8_t { SameVendor, FastestAtEqualQuality, Nvidia, Amd };
struct SourceChoice { TieBreak order = kTieBreak; Provider pin = kNone; };
constexpr SourceChoice fromSetting(Source s)
{
    return s == Source::FastestAtEqualQuality ? SourceChoice{ TieBreak::CostFirst, kNone }
         : s == Source::Nvidia ? SourceChoice{ kTieBreak, Provider::Nvidia }
         : s == Source::Amd ? SourceChoice{ kTieBreak, Provider::FidelityFx }
         : SourceChoice{ kTieBreak, kNone };
}

inline Plan decide(const std::vector<Need>& needs, Caps caps, const Cost& cost, SourceChoice choice = {})
{
    const TieBreak order = choice.order;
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
    if (choice.pin != kNone && servedMask) {   // the pin: it survived (1) = hardware has it and every served consumer takes it
        for (const auto& t : kTraits) if (((servedMask >> unsigned(t.c)) & 1u) && t.tier[size_t(choice.pin)] == kNo) plan.pinRefused |= 1u << unsigned(t.c);
        if (cand[size_t(choice.pin)]) { best = size_t(choice.pin); plan.pinned = true; }
    }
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
