// pm, the one runtime reader of the built-in Auto policies (schema/auto, embedded by gen.js): the order the ladder walks (step/ladder.h)
// and the order Decide's fill reads (decide.h, a16). Moved whole from step/ladder.h (a15) so the planner reads it without the stepper.
#pragma once
#include <algorithm>
#include <string>
#include <string_view>
#include "../settings/settings.h"   // AutoPreset
#include "policy.h"                 // the parser and the walk (nextDown / nextUp)
#include "policy_builtin.h"         // the built-in policies

namespace pm {

// a15: the policy of the user's preset, read with this binary's version (kBinaryVersion: gen.js copies it from filter/src/version.h),
// parsed once (a function-local static, safe from any thread; the filter's start line makes the first use). err: why it failed (the
// start line reports it, S8b W1)
struct LadderOrder { policy::Types types; policy::Policy policy; bool ok = false; std::string err; };
inline LadderOrder LadderOrderParse(const std::string& tb, const std::string& pb, const std::string& version)
{
    LadderOrder o;
    o.ok = policy::parseTypes(tb, version, nullptr, o.types, o.err) && policy::parsePolicy(pb, o.types, o.policy, o.err);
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
// a16: the fill's order question: does the preset's start order (protected most first) take type `a` before type `b`? Not parsed (reported
// at start): false for every pair
inline bool StartsBefore(AutoPreset p, std::string_view a, std::string_view b)
{
    const LadderOrder& o = LadderOrderOf(p);
    const auto at = [&](std::string_view t) { return std::find_if(o.policy.start.begin(), o.policy.start.end(), [&](const policy::Segment& g) { return g.type == t; }) - o.policy.start.begin(); };
    return o.ok && at(a) < at(b);
}

} // namespace pm
