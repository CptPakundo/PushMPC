// policy: contract of logic/auto/policy.h (P1). The embedded built-ins (schema/auto via gen_settings) parse, validate and are
// stored in canonical form; parse -> format -> parse is stable; an unknown type id is kept; every validation failure
// class rejects the WHOLE file (nothing half-read). Tool: logic_test --tool policy_format <out> <policy> <types> (or <out>
// <types>) writes the canonical form, for editing the built-ins.
#include "logic_test.h"
#include "logic/auto/policy.h"
#include "logic/auto/policy_builtin.h"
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
    // is the one home of the order: the core's slot lists that type's providers in the file's order, and Auto (0, bit set or
    // absent) resolves to the first = the shipped pick (today: PushFPS lock, PushFPS overlay, PushFlow, PushFPS NIS)
    namespace ea = pushmpc::eabi;
    // the row check: 0 = pass, else which check failed (1 type, 2 order, 3 first = today's pick, 4 resolve, 5 Auto gate, 6 graph run)
    auto rowFails = [](const Types& types, const ea::ImplSlot& slot, ea::Impl id, const char* autoPick, size_t count, uint32_t autoRuns) -> int {
        const Type* t = nullptr;
        for (auto& x : types.types) if (x.id == slot.type) t = &x;
        if (!t || t->kind != "choice") return 1;
        std::vector<std::string> order;                              // the slot's providers as types.json orders them
        for (auto& im : t->impls) for (auto* p : slot.providers) if (p && im.provider == p) order.push_back(p);
        if (order.size() != count) return 2;
        for (size_t i = 0; i < count; ++i) if (order[i] != slot.providers[i]) return 2;
        if (std::string(slot.providers[0]) != autoPick) return 3;
        PushCoreSettings s{}; s.extMask = PUSHCORE_EXT_IMPL_PICK; s.hudLock = s.subtitleHold = 1;
        for (uint32_t v = 0; v <= 15; ++v) {                         // 0 and out of range = Auto; n = the n-th provider
            s.implPick = v << slot.shift;
            const ea::Resolved res = ea::Resolve(s, false, false, true);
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
        if (ea::Resolve(s, false, false, true).pick(id) != 0) return 4;
        s.extMask = PUSHCORE_EXT_IMPL_PICK; s.hudLock = s.subtitleHold = 2;   // the setting on Auto: only the providers in autoRuns (a literal) run
        for (uint32_t v = 1; v <= count; ++v) {
            s.implPick = v << slot.shift;
            if (ea::Resolve(s, false, false, true).pick(id) != ((autoRuns >> (v - 1)) & 1u ? v - 1 : 0)) return 5;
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
        // sensitivity (each broken input fails for its own reason): types.json with the slot's first two providers swapped
        // -> order; both the file and the code table swapped (order agrees) -> the first option is not today's pick
        Types bad = T; ea::ImplSlot badSlot = slot;
        for (auto& x : bad.types) if (x.id == slot.type) for (auto& im : x.impls)
            im.provider = im.provider == slot.providers[0] ? slot.providers[1] : im.provider == slot.providers[1] ? slot.providers[0] : im.provider;
        CHECK_EQ(rowFails(bad, slot, r.slot, r.autoPick, r.count, r.autoRuns), 2);
        std::swap(badSlot.providers[0], badSlot.providers[1]);
        CHECK_EQ(rowFails(bad, badSlot, r.slot, r.autoPick, r.count, r.autoRuns), 3);
    }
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
