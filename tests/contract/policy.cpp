// policy: contract of logic/auto/policy.h (P1). The embedded built-ins (schema/auto via gen.js) parse, validate and are
// stored in canonical form; parse -> format -> parse is stable; an unknown type id is kept; every validation failure
// class rejects the WHOLE file (nothing half-read). The evaluator (nextDown / nextUp / fill) has ONE table against the live
// ladder and the spec rules (a15e). Tool: logic_test --tool policy_format <out> <policy> <types> (or <out>
// <types>) writes the canonical form, for editing the built-ins.
#include "logic_test.h"
#include "logic/auto/policy.h"
#include "logic/auto/policy_builtin.h"
#include "logic/auto/step/ladder.h"
#include "pushmpc/include/pushmpc/eabi_settings.h"
#include <fstream>
#include <sstream>

namespace {
using namespace pm::policy;
const char* kBinary = "1.0.0";

std::string Builtin(const char* id) {
    for (auto& f : builtin::kFiles) if (std::string(f.id) == id) return f.bytes;
    return {};
}
// replace one exact piece of a built-in's text (empty result when the piece is missing, so the case fails loudly)
std::string Rep(const std::string& s, const std::string& from, const std::string& to) {
    const size_t p = s.find(from);
    return p == std::string::npos ? std::string() : s.substr(0, p) + to + s.substr(p + from.size());
}
std::string ReadFile(const char* path) { std::ifstream f(path, std::ios::binary); std::stringstream b; b << f.rdbuf(); return b.str(); }
}  // namespace

LOGIC_MODULE(policy) {
    // ---- the embedded types file and the three built-in presets
    Types T; std::string err;
    const std::string types = Builtin("types");
    CHECK(parseTypes(types, kBinary, nullptr, T, err));
    CHECK_EQ(format(T), types);                                      // stored canonical: format(parse(x)) == x
    CHECK(T.loss.empty());                                           // the loss table ships empty (P11 fills it)
    for (auto& h : T.holds) CHECK(h.autoGap);                        // no shipped wait constants
    int presets = 0;
    for (auto& f : builtin::kFiles) {
        if (std::string(f.id) == "types") continue;
        ++presets;
        Policy p, q;
        CHECK(parsePolicy(f.bytes, T, p, err));
        CHECK_EQ(err, std::string());
        CHECK(p.readOnly);
        CHECK_EQ(format(p), std::string(f.bytes));
        CHECK(parsePolicy(format(p), T, q, err));                    // round trip
        CHECK_EQ(format(q), format(p));
    }
    CHECK_EQ(presets, 3);

    // ---- an unknown type id (written by a newer build) is kept and round-trips; a user copy may hold a number
    const std::string vis = Builtin("visuals");
    Policy p;
    const std::string fut = Rep(vis, "\"down\": [\n    ", "\"down\": [\n    {\"block\": \"future.kind\"},\n    ");
    CHECK(parsePolicy(fut, T, p, err));
    CHECK_EQ(format(p), fut);
    const std::string user = Rep(Rep(vis, "\"readOnly\": true", "\"readOnly\": false"), "\"holds\": []", "\"holds\": [\n    {\"type\": \"nr.size\", \"spareMs\": 2.25}\n  ]");
    CHECK(parsePolicy(user, T, p, err));
    CHECK_EQ(format(p), user);
    const std::string userUp = Rep(vis, "\"up\": \"mirror\"", "\"up\": [{\"step\": \"upscale.level\", \"from\": 2, \"to\": 3}, {\"step\": \"upscale.level\", \"from\": 0, \"to\": 1}]");
    CHECK(parsePolicy(userUp, T, p, err) && !p.upMirror && p.up.size() == 2);   // an explicit coming-back list
    Policy q;
    CHECK(parsePolicy(format(p), T, q, err) && format(q) == format(p));

    // ---- every failure class: whole reject, the result left empty
    const std::string down = "\"down\": [\n    {\"block\": \"upscale.anime\"},\n    {\"block\": \"upscale.level\"}";
    const struct { const char* name; std::string text; const char* want; } bad[] = {   // want: the error class it must report
        {"syntax", vis.substr(0, vis.size() / 2), "syntax"},
        {"duplicate key", Rep(vis, "\"readOnly\": true", "\"readOnly\": true, \"readOnly\": true"), "duplicate key"},
        {"bad number", Rep(vis, "\"format\": 1", "\"format\": 1.0.0"), "bad number"},
        {"format version", Rep(vis, "\"format\": 1", "\"format\": 2"), "not supported"},
        {"unknown field", Rep(vis, "\"readOnly\": true", "\"readOnly\": true, \"colour\": \"red\""), "unknown field"},
        {"wrong field type", Rep(vis, "\"readOnly\": true", "\"readOnly\": \"yes\""), "must be true or false"},
        {"edge twice", Rep(vis, down, "\"down\": [{\"block\": \"upscale.anime\"}, {\"block\": \"upscale.anime\"}, {\"block\": \"upscale.level\"}"), "edge listed twice"},
        {"edges out of order", Rep(vis, down, "\"down\": [{\"step\": \"upscale.level\", \"from\": 1, \"to\": 2}, {\"step\": \"upscale.level\", \"from\": 0, \"to\": 1}, {\"block\": \"upscale.anime\"}"), "out of order"},
        {"step not one level", Rep(vis, down, "\"down\": [{\"step\": \"upscale.level\", \"from\": 0, \"to\": 2}, {\"block\": \"upscale.anime\"}"), "one level down"},
        {"tier beyond levels", Rep(vis, down, "\"down\": [{\"step\": \"upscale.level\", \"from\": 4, \"to\": 5}, {\"block\": \"upscale.anime\"}"), "beyond upscale.level"},
        {"requires (down)", Rep(vis, "{\"block\": \"fg.multiplier\"},\n    {\"block\": \"fg.on\"}", "{\"block\": \"fg.on\"},\n    {\"block\": \"fg.multiplier\"}"), "needs fg.on"},
        {"requires (start)", Rep(vis, "{\"block\": \"fg.on\"},\n    {\"block\": \"lineart.hold\"}", "{\"block\": \"lineart.hold\"},\n    {\"block\": \"fg.on\"}"), "needs fg.on"},
        {"floor above ceiling", Rep(vis, "\"limits\": []", "\"limits\": [{\"type\": \"upscale.level\", \"ceiling\": 2, \"floor\": 1}]"), "floor above ceiling"},
        {"limit on a choice", Rep(vis, "\"limits\": []", "\"limits\": [{\"type\": \"fg.method\", \"ceiling\": 0, \"floor\": 1}]"), "levelled settings"},
        {"bad hold", Rep(Rep(vis, "\"readOnly\": true", "\"readOnly\": false"), "\"holds\": []", "\"holds\": [{\"type\": \"nr.size\", \"spareMs\": -1}]"), "spareMs"},
        {"number hold in a built-in", Rep(vis, "\"holds\": []", "\"holds\": [{\"type\": \"nr.size\", \"spareMs\": 2}]"), "a built-in waits"},
        {"plus sign", Rep(vis, "\"format\": 1", "\"format\": +1"), "bad token"},
        {"leading dot", Rep(vis, "\"format\": 1", "\"format\": .5"), "bad token"},
        {"bare e", Rep(vis, "\"format\": 1", "\"format\": e"), "bad token"},
        {"limit twice", Rep(vis, "\"limits\": []", "\"limits\": [{\"type\": \"upscale.level\", \"ceiling\": 0, \"floor\": 1}, {\"type\": \"upscale.level\", \"ceiling\": 1, \"floor\": 2}]"), "limit upscale.level: listed twice"},
        {"hold twice", Rep(Rep(vis, "\"readOnly\": true", "\"readOnly\": false"), "\"holds\": []", "\"holds\": [{\"type\": \"nr.size\", \"spareMs\": 1}, {\"type\": \"nr.size\", \"spareMs\": \"auto\"}]"), "policy hold nr.size: listed twice"},
        {"provider on a levelled setting", Rep(vis, down, "\"down\": [{\"step\": \"upscale.level\", \"from\": \"nvidia.vsr\", \"to\": \"amd.fsr\"}, {\"block\": \"upscale.anime\"}"), "takes tiers"},
    };
    for (auto& b : bad) {
        Policy x;
        const bool ok = !b.text.empty() && parsePolicy(b.text, T, x, err);
        logic_test::Report(lt_counts_, !b.text.empty() && !ok && err.find(b.want) != std::string::npos && x.id.empty() && x.down.empty(), b.name, __FILE__, __LINE__, err);
    }
    // types.json failure classes, same rule
    Declared adapter{{"upscale.level/nvidia.vsr", {"4", "3", "2"}}};   // a fake adapter that cannot apply level 1
    const std::string row = "\"loss\": [{\"type\": \"deband\", \"provider\": \"push.deband\", \"fromTier\": 0, \"toTier\": 1, \"content\": \"drawn\", \"loss\": 0.125, \"source\": \"test row\", \"confidence\": \"measured\"}]";
    Types t2;
    CHECK(parseTypes(Rep(types, "\"loss\": []", row), kBinary, nullptr, t2, err));   // a fake loss row: one scalar + source + confidence
    CHECK_EQ(format(t2), Rep(types, "\"loss\": []", "\"loss\": [\n    " + row.substr(9, row.size() - 10) + "\n  ]"));
    const struct { const char* name; std::string text; const Declared* d; const char* want; } badT[] = {
        {"types: native not declared by the adapter", types, &adapter, "not one the adapter declares"},
        {"types: minBinary newer than this build", Rep(types, "\"minBinary\": \"1.0.0\"", "\"minBinary\": \"9.1\""), nullptr, "needs version"},
        {"types: shipped number hold", Rep(types, "\"type\": \"nr.size\", \"spareMs\": \"auto\"", "\"type\": \"nr.size\", \"spareMs\": 1.5"), nullptr, "shipped holds"},
        {"types: loss row confidence", Rep(Rep(types, "\"loss\": []", row), "\"measured\"", "\"guessed\""), nullptr, "confidence must"},
        {"types: unknown requires", Rep(types, "\"requires\": [\"fg.on\"]", "\"requires\": [\"fg.gone\"]"), nullptr, "requires unknown type"},
        {"types: hold twice", Rep(types, "\"holds\": [\n    ", "\"holds\": [\n    {\"type\": \"nr.size\", \"spareMs\": \"auto\", \"source\": \"twice\"},\n    "), nullptr, "types hold nr.size: listed twice"},
        {"types: kind", Rep(types, "\"kind\": \"choice\"", "\"kind\": \"maybe\""), nullptr, "kind must"},
    };
    for (auto& b : badT) {
        Types x;
        const bool ok = !b.text.empty() && parseTypes(b.text, kBinary, b.d, x, err);
        logic_test::Report(lt_counts_, !b.text.empty() && !ok && err.find(b.want) != std::string::npos && x.types.empty(), b.name, __FILE__, __LINE__, err);
    }
    Declared full{{"upscale.level/nvidia.vsr", {"4", "3", "2", "1"}}, {"fg.on/push.fg", {"on", "off"}}, {"upscale.method/nvidia.vsr", {"Rtx"}}};
    CHECK(parseTypes(types, kBinary, &full, t2, err));               // the declared set accepts what it declares

    // ---- the switch choice types (patches/engine/sources.json switch rows; E-ABI EXT_IMPL_PICK): one row per type. types.json
    // is the one home of the order (the slot's providers in the file's order: tests/contract/core_wire.cpp, through the generated wire rows), and Auto (0, bit set or
    // absent) resolves to the first = the shipped pick (today: PushFPS lock, PushFPS overlay, PushFlow, PushFPS NIS)
    namespace ea = pushmpc::eabi;
    // the row check: 0 = pass, else which check failed (1 type, 3 first = today's pick, 4 resolve, 5 Auto gate, 6 graph run)
    auto rowFails = [](const Types& types, const ea::ImplSlot& slot, ea::Impl id, const char* autoPick, size_t count, uint32_t autoRuns) -> int {
        const Type* t = nullptr;
        for (auto& x : types.types) if (x.id == slot.type) t = &x;
        if (!t || t->kind != "choice") return 1;
        if (std::string(slot.providers[0]) != autoPick) return 3;
        PushCoreSettings s{}; s.extMask = PUSHCORE_EXT_IMPL_PICK; s.hudLock = s.subtitleHold = 1;
        for (uint32_t v = 0; v <= 15; ++v) {                         // 0 and out of range = Auto; n = the n-th provider
            s.implPick = v << slot.shift;
            const ea::Resolved res = ea::Resolve(s, ea::Facts{true, true, true, true, true}, false, true);
            if (res.pick(id) != (v >= 1 && v <= count ? v - 1 : 0)) return 4;
            // 6 graph run (PicksRun; the engine describes PushFPS's pass when PushSubtitlesWanted): in the graph, the asked provider runs and nothing reads replaced; out of it, 0 and no
            // replaced line; the sign hold's PushFPS pass described: a Veyra subtitle pick yields (runs PushFPS's, replaced, yielded);
            // that graph is also same-size (no SR stage described): the NIS slot reads 0
            const bool yields = id == ea::Impl::Subtitle && v == 2, veyraRife = res.pick(ea::Impl::Rife) == 1, veyraNis = res.pick(ea::Impl::Nis) == 1;
            const ea::GraphPicks in = ea::PicksRun(res, s.implPick, {true, true, ea::PushSubtitlesWanted(res, true, false), true, veyraRife, true, veyraNis}),
                                 out = ea::PicksRun(res, s.implPick, {false, false, false, false, veyraRife, false, veyraNis}),
                                 sign = ea::PicksRun(res, s.implPick, {true, true, ea::PushSubtitlesWanted(res, true, true), true, veyraRife, false, veyraNis});
            if (((in.run >> slot.shift) & 15u) != res.pick(id) + 1u || in.replaced || out.run || out.replaced
                || ((sign.run >> slot.shift) & 15u) != (id == ea::Impl::Nis ? 0u : yields ? 1u : res.pick(id) + 1u) || sign.replaced != (yields ? 1u << size_t(id) : 0u) || sign.yielded != yields
                // that pass's band part (any pick, yields included): Subtitle Hold Off holds nothing; On holds; Auto only once its gate found text
                || ea::PushBandOn(0, true) || !ea::PushBandOn(1, false) || ea::PushBandOn(2, false) || !ea::PushBandOn(2, true) || !ea::PushBandOn(3, false)) return 6;
        }
        s.extMask = 0; s.implPick = 2u << slot.shift;               // an older caller (bit absent): Auto
        if (ea::Resolve(s, ea::Facts{true, true, true, true, true}, false, true).pick(id) != 0) return 4;
        s.extMask = PUSHCORE_EXT_IMPL_PICK; s.hudLock = s.subtitleHold = 2;   // the setting on Auto: only the providers in autoRuns (a literal) run
        for (uint32_t v = 1; v <= count; ++v) {
            s.implPick = v << slot.shift;
            if (ea::Resolve(s, ea::Facts{true, true, true, true, true}, false, true).pick(id) != ((autoRuns >> (v - 1)) & 1u ? v - 1 : 0)) return 5;
        }
        return 0;
    };
    // autoRuns (literal, not read from the gated table under test): the providers a setting on Auto may run, bit n = provider n
    struct Row { ea::Impl slot; const char* autoPick; uint8_t count; uint32_t autoRuns; };
    const Row rows[] = {{ea::Impl::Hud, "pushfps.hudlock", 3, 1}, {ea::Impl::Subtitle, "pushfps.overlay", 2, 1},
                        {ea::Impl::Rife, "push.flow", 2, 3}, {ea::Impl::Nis, "pushfps.nis", 2, 3}};
    for (const Row& r : rows) {
        const ea::ImplSlot& slot = ea::kImplSlots[size_t(r.slot)];
        CHECK_EQ(rowFails(T, slot, r.slot, r.autoPick, r.count, r.autoRuns), 0);
        CHECK_EQ(rowFails(T, slot, r.slot, r.autoPick, r.count, r.autoRuns ^ 2u), 5);   // the Auto gate: a wrong expectation fails
        // sensitivity: the code table's first two providers swapped -> the first option is not today's pick
        ea::ImplSlot badSlot = slot;
        std::swap(badSlot.providers[0], badSlot.providers[1]);
        CHECK_EQ(rowFails(T, badSlot, r.slot, r.autoPick, r.count, r.autoRuns), 3);
    }

    // ---- a15e: the evaluator's ONE table over the three built-ins. Ladder rows: the live ladder (step/ladder.h LadderDownList /
    // LadderUpList) is the expectation, read as policy state under step-d1 s5's reading (a15d settles it, NOT this table):
    // fg.multiplier's context levels = full k, the half-step k/2 (where it exists), the 2X midpoints; none = fg.on off; the
    // swap rungs at their floor (today they run behind a live rung). EXPECTED-GAP rows pin the evaluator's answer where the data
    // cannot say today's rung (a15d): they fail the day the data says it, so the fix is seen.
    using pm::costs::Estimate; using pm::costs::Confidence;
    const Effective known = [](const Edge&) { return Estimate{ 1.0, 1.0, Confidence::Measured }; };
    const char* swaps[] = { "upscale.anime", "upscale.level", "deband", "nr.size" };
    auto at = [&](const pm::LadderPos& p, const pm::RungAvail& a, bool swapsDown) {
        State s; const int n = a.half >= 2 ? 3 : 2;
        s.levels["fg.multiplier"] = n;
        s.tier["fg.multiplier"] = p.level >= 1 ? n - 1 : p.halfOn ? 1 : 0;
        s.tier["fg.on"] = p.level >= 2 ? 1 : 0;
        for (const char* id : swaps) s.tier[id] = swapsDown ? int(T.find(id)->impls.front().levels.size()) - 1 : 0;
        return s;
    };
    auto edgeOf = [&](const pm::LadderPos& from, const pm::LadderPos& to, const pm::RungAvail& a) -> Edge {
        if (to.rung2On) return {};   // rung 2: no type, no level in the data
        const State x = at(from, a, true), y = at(to, a, true);
        for (const char* id : { "fg.multiplier", "fg.on" }) if (x.tier.at(id) != y.tier.at(id)) return { id, x.tier.at(id), y.tier.at(id) };
        return {};
    };
    auto same = [](const Edge& a, const Edge& b) { return a.set() && a.type == b.type && a.from == b.from && a.to == b.to; };
    const pm::LadderPos full{}, half{ 0, false, true }, x2{ 1, false, false }, none{ 2, false, false };
    const pm::RungAvail halfOnly{ false, 4 }, neither{}, both{ true, 4 };
    struct LRow { const char* name; pm::LadderPos pos; pm::RungAvail av; bool down, swapsDown; Edge gapPin; };
    const LRow lrows[] = {
        { "full -> half", full, halfOnly, true, true, {} },
        { "half -> 2X", half, halfOnly, true, true, {} },
        { "2X -> none", x2, halfOnly, true, true, {} },
        { "full -> 2X (no half-step)", full, neither, true, true, {} },
        { "none -> 2X", none, halfOnly, false, true, {} },
        { "2X -> half", x2, halfOnly, false, true, {} },
        { "half -> full", half, halfOnly, false, true, {} },
        { "2X -> full (no half-step)", x2, neither, false, true, {} },
        { "EXPECTED-GAP a15d: full -> rung 2 (the evaluator takes the half)", full, both, true, true, { "fg.multiplier", 0, 1 } },
        { "EXPECTED-GAP a15d: half -> rung 2 on the way up (the evaluator takes full)", half, both, false, true, { "fg.multiplier", 1, 0 } },
        { "EXPECTED-GAP a15d: the swap rungs behind a live rung (the evaluator gives up the anime upscaler first)", full, halfOnly, true, false, { "upscale.anime", 0, 1 } },
    };
    int presetsRun = 0, equalRows = 0, gapRows = 0;
    for (auto& f : builtin::kFiles) {
        if (std::string(f.id) == "types") continue;
        Policy P; CHECK(parsePolicy(f.bytes, T, P, err));
        ++presetsRun;
        for (const LRow& r : lrows) {
            const pm::LadderPos live = r.down ? pm::LadderDownList(r.pos, r.av) : pm::LadderUpList(r.pos, r.av);
            const State s = at(r.pos, r.av, r.swapsDown);
            const Answer got = r.down ? nextDown(T, P, s, known) : nextUp(T, P, s, known);
            const bool eq = same(got.edge, edgeOf(r.pos, live, r.av));
            if (r.gapPin.set()) { CHECK(!eq); CHECK(same(got.edge, r.gapPin)); gapRows += !eq && same(got.edge, r.gapPin); }
            else { CHECK(eq); equalRows += eq; }
            if (r.gapPin.set() ? !same(got.edge, r.gapPin) : !eq) std::printf("policy table %s / %s: got %s %d->%d (%s)\n", f.id, r.name, got.edge.type.c_str(), got.edge.from, got.edge.to, got.why.c_str());
        }
        // rules rows (spec notes-p4 A), same state: everything at the top, the half-step there
        const State top = at(full, halfOnly, false);
        const Effective anime0 = [](const Edge& e) { return Estimate{ e.type == "upscale.anime" ? 0.0 : 1.0, 1.0, Confidence::Measured }; };
        Answer a = nextDown(T, P, top, anime0);                       // a non-effective edge (measured saving 0) passes through
        CHECK(same(a.edge, { "upscale.level", 0, 1 }) && a.why.find("saves nothing") != std::string::npos);
        a = nextDown(T, P, top, [](const Edge&) { return Estimate{}; });   // no measurement yet: taken (the live meter answers after)
        CHECK(same(a.edge, { "upscale.anime", 0, 1 }));
        Policy pin = P; pin.limits.push_back({ "upscale.anime", 0, 0 });   // a pin (ceiling == floor) never moves
        CHECK(same(nextDown(T, pin, top, known).edge, { "upscale.level", 0, 1 }));
        Policy fut = P; fut.down.insert(fut.down.begin(), Segment{ Segment::Block, "future.kind" });   // an unknown id is skipped
        CHECK(same(nextDown(T, fut, top, known).edge, { "upscale.anime", 0, 1 }));
        Policy ceil = P; ceil.limits.push_back({ "upscale.level", 1, 3 });   // up never above the ceiling
        State one = top; one.tier["upscale.level"] = 1;
        CHECK(!nextUp(T, ceil, one, known).edge.set());
        // down to the bottom, then back up: every edge once, motion.source never, the same state again
        State s = top; int downs = 0, ups = 0; bool motion = false;
        for (Answer d = nextDown(T, P, s, known); d.edge.set() && downs < 50; d = nextDown(T, P, s, known)) { s.tier[d.edge.type] = d.edge.to; ++downs; motion |= d.edge.type == "motion.source"; }
        CHECK_EQ(downs, 10);                                          // anime 1 + level 3 + deband 1 + NR size 2 + multiplier 2 + FG 1
        CHECK(!motion && nextDown(T, P, s, known).why == "nothing left to give up");
        const State bottom = s;
        for (Answer u = nextUp(T, P, s, known); u.edge.set() && ups < 50; u = nextUp(T, P, s, known)) { s.tier[u.edge.type] = u.edge.to; ++ups; }
        CHECK_EQ(ups, 10);
        for (auto& [id, t] : top.tier) CHECK_EQ(s.tier[id], t);
        // fill: the start order (protected most first) while the cost fits, to a fixed point; FG comes back first in all three
        const State f2 = fill(T, P, bottom, 2.5, known);
        int moved = 0; for (auto& [id, t] : bottom.tier) moved += t - (f2.tier.count(id) ? f2.tier.at(id) : 0);
        CHECK_EQ(moved, 2);
        CHECK_EQ(f2.tier.at("fg.on"), 0);
        const State all = fill(T, P, bottom, 100.0, known);
        for (auto& [id, t] : top.tier) CHECK_EQ(all.tier.at(id), t);
        CHECK(fill(T, P, all, 100.0, known).tier == all.tier);       // a fixed point
        CHECK(fill(T, P, bottom, 100.0, [](const Edge&) { return Estimate{}; }).tier == bottom.tier);   // no cost known: nothing taken (Standard 6)
    }
    CHECK_EQ(presetsRun, 3);
    std::printf("policy table: %d equal rows, %d EXPECTED-GAP rows (a15d) over %d built-ins\n", equalRows, gapRows, presetsRun);
}

LOGIC_TOOL(policy_format) {   // writes the file itself (byte-exact LF; stdout is text mode on Windows)
    if (argc < 2) { std::printf("usage: policy_format <out> <types.json> | <out> <policy.json> <types.json>\n"); return 2; }
    Types T; std::string err;
    if (!parseTypes(ReadFile(argc > 2 ? argv[2] : argv[1]), kBinary, nullptr, T, err)) { std::printf("types: %s\n", err.c_str()); return 1; }
    std::string s = format(T);
    if (argc > 2) {
        Policy p;
        if (!parsePolicy(ReadFile(argv[1]), T, p, err)) { std::printf("policy: %s\n", err.c_str()); return 1; }
        s = format(p);
    }
    std::ofstream(argv[0], std::ios::binary) << s;
    return 0;
}
