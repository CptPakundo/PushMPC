// pm, the one runtime reader of the built-in Auto policies (schema/auto, embedded by gen.js): the order the ladder walks (step/ladder.h)
// and the order Decide's fill reads (decide.h, a16). Moved whole from step/ladder.h (a15) so the planner reads it without the stepper.
#pragma once
#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
#include "../settings/settings.h"   // Running's settings
#include "policy.h"                 // the parser and the walk (nextDown / nextUp)
#include "nr_size.h"                // S11: NrSizeDeclared, the natives the planner reads (the size rows only: no cost model here)
#include "plan_types.h"             // Running

namespace pm {

// a15: the policy of the user's preset, parsed once (a function-local static, safe from any thread; the filter's start line makes the first use). err: why it failed (the
// start line reports it, S8b W1)
// S10 (DR-L2-1 amended): the per-frame-cost rungs, their order and what may move mid-video come from the DATA: rungs = the picture
// types of the down order (one entry per type, in that order); half = the down order's frame-rate type that moves live; facts = every
// other down type (no path mid-video). A picture step may stand behind a frame step: a state's `level` is the admission level (step/ladder.h:
// 0 full, 1 the 2X midpoints, 2 no made pictures) from which it may be asked, so what the list gives up first is given up first
// S15 (DR-P2): a cost CODE is an index into `states`, the policy's walk built once here by the one walker (policy.h nextDown / nextUp,
// every rung edge taken, the half and the facts pinned at 0): 0 = the top, 1..n = the down chain, then every state the policy's own
// up list reaches (and the down steps from those). A state is a tier per rung, its next state down / up (-1 = none), its depth (the
// tiers given up) and the rung whose move entered it (the log's step name). The ladder word carries kLadderWordStates codes: a policy
// reaching more fails its parse with the limit named; so does a state whose up steps never lead back to the top
constexpr int kLadderWordStates = 32;   // costAsk's five bits in the ladder word (step/ladder.h LadderPack)
struct LadderRung { std::string type, label; };
struct CostState { std::vector<int> tier; int down = -1, up = -1, depth = 0, via = 0, level = 0; };
struct LadderOrder { policy::Types types; policy::Policy policy; bool ok = false; std::string err; std::vector<LadderRung> rungs; std::string half; std::vector<std::string> facts; std::vector<CostState> states;
    std::string unread; };   // the policy's autoOn / autoOff names that are no switch of types.json, each in an unknown key's words; the rest of the file counts
inline int LadderRungIndex(const LadderOrder& o, std::string_view type) { for (size_t i = 0; i < o.rungs.size(); ++i) if (o.rungs[i].type == type) return int(i); return -1; }
inline const CostState* LadderAt(const LadderOrder& o, int code) { return code >= 0 && code < int(o.states.size()) ? &o.states[size_t(code)] : nullptr; }
// the admission level a rung's edge stands behind: after the frame-rate type that moves live the lowest count, after any other none at all
inline int LadderEdgeLevel(const LadderOrder& o, std::string_view type, int tier)
{
    int level = 0;
    for (const policy::Segment& g : o.policy.down) for (const policy::Segment& m : g.kind == policy::Segment::Auto ? g.members : std::vector<policy::Segment>{ g }) {
        if (m.type == type && (m.from.tier < 0 || (tier >= m.from.tier && tier < m.to.tier))) return level;
        if (const policy::Type* t = o.types.find(m.type); t && t->onScreen == "frameRate") level = std::max(level, t->reach == "live" ? 1 : 2);
    }
    return level;
}
inline void LadderStatesBuild(LadderOrder& o)
{
    policy::State s; s.facts.push_back({ o.half, 0, 0 }); for (auto& t : o.facts) s.facts.push_back({ t, 0, 0 });
    const policy::Effective all = [](const policy::Edge&) { return costs::Estimate{ 1.0, 1.0, costs::Confidence::Measured }; };
    const auto next = [&](size_t i, bool down) {   // the walker's next state from state i; a tier vector not seen yet is appended
        for (size_t r = 0; r < o.rungs.size(); ++r) s.tier[o.rungs[r].type] = o.states[i].tier[r];
        const policy::Edge e = (down ? policy::nextDown(o.types, o.policy, s, all) : policy::nextUp(o.types, o.policy, s, all)).edge;
        const int r = LadderRungIndex(o, e.type);
        if (r < 0) return -1;
        CostState n{ o.states[i].tier, -1, -1, o.states[i].depth + (down ? 1 : -1), r }; n.tier[size_t(r)] = e.to;
        for (size_t k = 0; k < o.states.size(); ++k) if (o.states[k].tier == n.tier) return int(k);
        o.states.push_back(n); return int(o.states.size()) - 1;
    };
    o.states = { CostState{ std::vector<int>(o.rungs.size(), 0) } };   // the top: each rung at the limit the policy always holds it to (none: tier 0)
    for (const policy::Limit& l : o.policy.limits) if (const int r = LadderRungIndex(o, l.type); r >= 0 && l.when.empty()) o.states[0].tier[size_t(r)] = l.ceiling;
    for (size_t i = 0;;) { const int d = next(i, true); o.states[i].down = d; if (d <= 0) break; i = size_t(d); }   // the down chain first: 1..n
    for (size_t i = 0; i < o.states.size(); ++i) {   // then the closure: every state's up step, and the down step of states the up steps added
        const int u = next(i, false); o.states[i].up = u;
        if (o.states[i].down < 0) { const int d = next(i, true); o.states[i].down = d; }
    }
    for (CostState& s : o.states) for (size_t r = 0; r < o.rungs.size(); ++r) for (int t = o.states[0].tier[r]; t < s.tier[r]; ++t) s.level = std::max(s.level, LadderEdgeLevel(o, o.rungs[r].type, t));
    if (o.states.size() > size_t(kLadderWordStates)) { o.ok = false; o.err = "the policy's cost steps reach " + std::to_string(o.states.size()) + " states, the ladder word holds " + std::to_string(kLadderWordStates); return; }
    for (size_t i = 1; i < o.states.size(); ++i) {
        int j = int(i); while (j > 0) j = o.states[size_t(j)].up;
        if (j == 0) continue;
        size_t at = i; while (o.states[at].up > 0) at = size_t(o.states[at].up);
        const auto r = std::mismatch(o.states[at].tier.begin(), o.states[at].tier.end(), o.states[0].tier.begin()).first - o.states[at].tier.begin();
        o.ok = false; o.err = "the up order never takes " + o.rungs[size_t(r)].type + " back"; return;
    }
}
inline LadderOrder LadderOrderParse(const std::string& tb, const std::string& pb)
{
    LadderOrder o;
    static const policy::Declared reads{ NrSizeDeclared() };   // S11: a native the planner cannot read fails here, with its reason
    o.ok = policy::parseTypes(tb, &reads, o.types, o.err) && policy::parsePolicy(pb, o.types, o.policy, o.err);
    for (const policy::Segment& g : o.policy.down) for (const policy::Segment& m : g.kind == policy::Segment::Auto ? g.members : std::vector<policy::Segment>{ g }) {
        const policy::Type* t = o.types.find(m.type);
        if (!t) continue;
        if (const size_t lv = t->impls.empty() ? 0 : t->impls.front().levels.size(); t->onScreen == "picture" && lv >= 2) { if (LadderRungIndex(o, t->id) < 0) o.rungs.push_back({ t->id, t->label }); continue; }
        (t->onScreen == "frameRate" && t->reach == "live" && o.half.empty() ? o.half : o.facts.emplace_back()) = t->id;
    }
    if (o.ok) LadderStatesBuild(o);
    const auto say = [&](const char* list, const std::vector<policy::AutoName>& names) { for (const policy::AutoName& n : names) if (!o.types.switchOf(n.name)) o.unread += (o.unread.empty() ? "" : "; ") + policy::detail::NotHeld(list, n.name); };
    say("autoOn", o.policy.autoOn); say("autoOff", o.policy.autoOff);
    return o;
}
// a16 #10 (LAD-UI3 C3): the spare an up step of `type` waits for: the preset's hold for it when it is a number (the first layer's that names it; user
// copies only: the parser refuses a shipped number), else the derived gap ("auto")
inline double HoldSpareMs(const LadderOrder& o, std::string_view type, double derived)
{
    const auto in = [&](const policy::Layer& x) -> const policy::Hold* { for (const policy::Hold& h : x.holds) if (h.type == type) return &h; return nullptr; };
    const policy::Layer* l = policy::Owner(o.policy, in); const policy::Hold* h = l ? in(*l) : nullptr;
    return h && !h->autoGap ? h->ms : derived;
}
// the state table's queries (S15): a rung's tier under a code (0 = top; not a rung or not a state: 0), the next code down / up (-1 =
// none), the tiers a code gives up, the log's step name (the rung whose move entered the code; the top: the first rung)
inline int CostTier(const LadderOrder& o, std::string_view type, int code) { const CostState* s = LadderAt(o, code); const int r = LadderRungIndex(o, type); return s && r >= 0 ? s->tier[size_t(r)] : 0; }
inline int LadderDown(const LadderOrder& o, int code) { const CostState* s = LadderAt(o, code); return s ? s->down : -1; }
inline int LadderLevel(const LadderOrder& o, int code) { const CostState* s = LadderAt(o, code); return s ? s->level : 0; }
// the code a step has by its name, "deband:off" (type : the level's id); -1 = no step of this list's down chain
inline int LadderCode(const LadderOrder& o, std::string_view step)
{
    const size_t at = step.find(':'); const policy::Type* t = o.types.find(std::string(step.substr(0, at)));
    if (t && at != std::string_view::npos) for (int k = LadderDown(o, 0); k > 0; k = LadderDown(o, k))
        if (const CostState* s = LadderAt(o, k); o.rungs[size_t(s->via)].type == t->id && t->impls.front().levels[size_t(s->tier[size_t(s->via)])].id == step.substr(at + 1)) return k;
    return -1;
}
inline int LadderUp(const LadderOrder& o, int code) { const CostState* s = LadderAt(o, code); return s ? s->up : -1; }
// S16 (P2b): code a gives up more than code b (its depth is larger): THE compare of two codes (an own up list's states are not ordered
// by index); a code not in the table reads depth 0, as CostTier reads tier 0
inline bool LadderDeeper(const LadderOrder& o, int a, int b) { const CostState *x = LadderAt(o, a), *y = LadderAt(o, b); return (x ? x->depth : 0) > (y ? y->depth : 0); }
// S11, the one walk rule: a rung moves only the type it names, and at the half (the ladder lowered the frame rate) only the half's type
// (the data's o.half) moves: every other type keeps what the running graph runs. Decide asks it per planner block
inline bool LadderHolds(const LadderOrder& o, const Running& run, std::string_view type) { return run.halfHold && type != o.half; }
inline const char* LadderStepName(const LadderOrder& o, int code)
{
    const CostState* s = LadderAt(o, code);
    return o.rungs.empty() ? "per-frame cost" : o.rungs[s ? size_t(s->via) : 0].label.c_str();
}
// S16 (P2c): a move's name from its two states: the rung whose tier differs (an own up step need not undo the rung that entered `from`);
// no difference or a code not in the table: from's name
inline const char* LadderStepName(const LadderOrder& o, int from, int to)
{
    const CostState *a = LadderAt(o, from), *b = LadderAt(o, to);
    for (size_t r = 0; a && b && r < o.rungs.size(); ++r) if (a->tier[r] != b->tier[r]) return o.rungs[r].label.c_str();
    return LadderStepName(o, from);
}

} // namespace pm
