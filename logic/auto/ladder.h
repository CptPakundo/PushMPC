// pm, the one runtime reader of the built-in Auto policies (schema/auto, embedded by gen.js): the order the ladder walks (step/ladder.h)
// and the order Decide's fill reads (decide.h, a16). Moved whole from step/ladder.h (a15) so the planner reads it without the stepper.
#pragma once
#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
#include "../settings/settings.h"   // AutoPreset
#include "policy.h"                 // the parser and the walk (nextDown / nextUp)
#include "policy_builtin.h"         // the built-in policies
#include "nr_cost.h"                // S11: NrSizeDeclared, the natives the planner reads

namespace pm {

// a15: the policy of the user's preset, read with this binary's version (kBinaryVersion: gen.js copies it from filter/src/version.h),
// parsed once (a function-local static, safe from any thread; the filter's start line makes the first use). err: why it failed (the
// start line reports it, S8b W1)
// S10 (DR-L2-1 amended): the per-frame-cost rungs, their order and what may move mid-video come from the DATA: rungs = the picture
// types of the down order before its first frame-rate type, in that order (a rung's tier n >= 1 is code first + n - 1; the codes nest:
// a code holds every rung at the tier it reaches); half = the down order's frame-rate type that moves live; facts = every other down
// type (no path mid-video). The ladder word carries codes 0..kLadderCostAskBits: a down order needing more fails with its reason
constexpr uint32_t kLadderCostAskBits = 0x7u;   // costAsk's three bits (0..7) in the ladder word (step/ladder.h LadderPack)
struct LadderRung { std::string type, label; int first = 0, tiers = 0; };
struct LadderOrder { policy::Types types; policy::Policy policy; bool ok = false; std::string err; std::vector<LadderRung> rungs; std::string half; std::vector<std::string> facts; };
inline int LadderCodes(const LadderOrder& o) { return o.rungs.empty() ? 0 : o.rungs.back().first + o.rungs.back().tiers - 1; }
inline LadderOrder LadderOrderParse(const std::string& tb, const std::string& pb, const std::string& version)
{
    LadderOrder o;
    static const policy::Declared reads{ NrSizeDeclared() };   // S11: a native the planner cannot read fails here, with its reason
    o.ok = policy::parseTypes(tb, version, &reads, o.types, o.err) && policy::parsePolicy(pb, o.types, o.policy, o.err);
    bool rate = false;
    for (const policy::Segment& g : o.policy.down) for (const policy::Segment& m : g.kind == policy::Segment::Auto ? g.members : std::vector<policy::Segment>{ g }) {
        const policy::Type* t = o.types.find(m.type);
        if (!t) continue;
        if (const size_t lv = t->impls.empty() ? 0 : t->impls.front().levels.size(); !rate && t->onScreen == "picture" && lv >= 2) { o.rungs.push_back({ t->id, t->label, LadderCodes(o) + 1, int(lv) - 1 }); continue; }
        rate = rate || t->onScreen == "frameRate";
        (t->onScreen == "frameRate" && t->reach == "live" && o.half.empty() ? o.half : o.facts.emplace_back()) = t->id;
    }
    if (o.ok && LadderCodes(o) > int(kLadderCostAskBits)) { o.ok = false; o.err = "the down order needs " + std::to_string(LadderCodes(o)) + " cost codes, the ladder word carries " + std::to_string(kLadderCostAskBits); }
    return o;
}
inline LadderOrder LadderOrderLoad(std::string_view id)
{
    std::string tb, pb, none;
    for (auto& f : policy::builtin::kFiles) (std::string_view(f.id) == "types" ? tb : std::string_view(f.id) == id ? pb : none) = f.bytes;
    LadderOrder o = LadderOrderParse(tb, pb, policy::builtin::kBinaryVersion);
    if (!o.ok) o.err = std::string(id) + ": " + o.err;
    return o;
}
inline const LadderOrder& LadderOrderOf(AutoPreset p)
{
    static const LadderOrder vis = LadderOrderLoad("visuals"), smo = LadderOrderLoad("smoothness");
    return p == AutoPreset::Smoothness ? smo : vis;
}
// the start report: "ok", or each failed built-in with its error (without a policy the ladder has no cost step and no half)
inline std::string LadderOrderReport()
{
    std::string r;
    for (AutoPreset p : { AutoPreset::Visuals, AutoPreset::Smoothness }) if (!LadderOrderOf(p).ok) r += (r.empty() ? "" : "; ") + LadderOrderOf(p).err;
    return r.empty() ? "ok" : "FAILED " + r;
}
// a16: the fill's order question: does the order's start (protected most first) take type `a` before type `b`? Not parsed (reported
// at start): false for every pair
inline bool StartsBefore(const LadderOrder& o, std::string_view a, std::string_view b)
{
    const auto at = [&](std::string_view t) { return std::find_if(o.policy.start.begin(), o.policy.start.end(), [&](const policy::Segment& g) { return g.type == t; }) - o.policy.start.begin(); };
    return o.ok && at(a) < at(b);
}
// the code map (S10, from the data): a rung's tier under a code (0 = top; not a rung: 0), a rung's code for a tier, the log's step name
inline const LadderRung* LadderRungOf(const LadderOrder& o, std::string_view type) { for (auto& r : o.rungs) if (r.type == type) return &r; return nullptr; }
inline int CostTier(const LadderOrder& o, std::string_view type, int code) { const LadderRung* r = LadderRungOf(o, type); return r ? std::clamp(code - r->first + 1, 0, r->tiers) : 0; }
inline int CostCodeOf(const LadderOrder& o, std::string_view type, int tier) { const LadderRung* r = LadderRungOf(o, type); return r && tier > 0 ? r->first + tier - 1 : 0; }
// S11, the one walk rule: a rung moves only the type it names, and at the half (the ladder lowered the frame rate) only the half's type
// (the data's o.half) moves: every other type keeps what the running graph runs. Decide asks it per planner block
inline bool LadderHolds(const LadderOrder& o, const Running& run, std::string_view type) { return run.halfHold && type != o.half; }
inline const char* LadderStepName(AutoPreset p, int code)
{
    const LadderOrder& o = LadderOrderOf(p); const char* n = o.rungs.empty() ? "per-frame cost" : o.rungs.front().label.c_str();
    for (auto& r : o.rungs) if (code >= r.first) n = r.label.c_str();
    return n;
}

} // namespace pm
