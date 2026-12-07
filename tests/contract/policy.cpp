// policy: contract of logic/auto/policy.h (P1). The embedded built-ins (schema/auto via gen_policy) parse, validate and are
// stored in canonical form; parse -> format -> parse is stable; an unknown type id is kept; every validation failure
// class rejects the WHOLE file (nothing half-read). Tool: logic_test --tool policy_format <out> <policy> <types> (or <out>
// <types>) writes the canonical form, for editing the built-ins.
#include "logic_test.h"
#include "logic/auto/policy.h"
#include "logic/auto/policy_builtin.h"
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
    const struct { const char* name; std::string text; } bad[] = {
        {"syntax", vis.substr(0, vis.size() / 2)},
        {"duplicate key", Rep(vis, "\"readOnly\": true", "\"readOnly\": true, \"readOnly\": true")},
        {"bad number", Rep(vis, "\"format\": 1", "\"format\": 1.0.0")},
        {"format version", Rep(vis, "\"format\": 1", "\"format\": 2")},
        {"unknown field", Rep(vis, "\"readOnly\": true", "\"readOnly\": true, \"colour\": \"red\"")},
        {"wrong field type", Rep(vis, "\"readOnly\": true", "\"readOnly\": \"yes\"")},
        {"edge twice", Rep(vis, down, "\"down\": [{\"block\": \"upscale.anime\"}, {\"block\": \"upscale.anime\"}, {\"block\": \"upscale.level\"}")},
        {"edges out of order", Rep(vis, down, "\"down\": [{\"step\": \"upscale.level\", \"from\": 1, \"to\": 2}, {\"step\": \"upscale.level\", \"from\": 0, \"to\": 1}, {\"block\": \"upscale.anime\"}")},
        {"step not one level", Rep(vis, down, "\"down\": [{\"step\": \"upscale.level\", \"from\": 0, \"to\": 2}, {\"block\": \"upscale.anime\"}")},
        {"tier beyond levels", Rep(vis, down, "\"down\": [{\"step\": \"upscale.level\", \"from\": 4, \"to\": 5}, {\"block\": \"upscale.anime\"}")},
        {"requires (down)", Rep(vis, "{\"block\": \"fg.multiplier\"},\n    {\"block\": \"fg.on\"}", "{\"block\": \"fg.on\"},\n    {\"block\": \"fg.multiplier\"}")},
        {"requires (start)", Rep(vis, "{\"block\": \"fg.on\"},\n    {\"block\": \"lineart.hold\"}", "{\"block\": \"lineart.hold\"},\n    {\"block\": \"fg.on\"}")},
        {"floor above ceiling", Rep(vis, "\"limits\": []", "\"limits\": [{\"type\": \"upscale.level\", \"ceiling\": 2, \"floor\": 1}]")},
        {"limit on a choice", Rep(vis, "\"limits\": []", "\"limits\": [{\"type\": \"fg.method\", \"ceiling\": 0, \"floor\": 1}]")},
        {"bad hold", Rep(Rep(vis, "\"readOnly\": true", "\"readOnly\": false"), "\"holds\": []", "\"holds\": [{\"type\": \"nr.size\", \"spareMs\": -1}]")},
        {"number hold in a built-in", Rep(vis, "\"holds\": []", "\"holds\": [{\"type\": \"nr.size\", \"spareMs\": 2}]")},
        {"provider on a levelled setting", Rep(vis, down, "\"down\": [{\"step\": \"upscale.level\", \"from\": \"nvidia.vsr\", \"to\": \"amd.fsr\"}, {\"block\": \"upscale.anime\"}")},
    };
    for (auto& b : bad) {
        Policy x;
        const bool ok = !b.text.empty() && parsePolicy(b.text, T, x, err);
        logic_test::Report(lt_counts_, !b.text.empty() && !ok && !err.empty() && x.id.empty() && x.down.empty(), b.name, __FILE__, __LINE__, err);
    }
    // types.json failure classes, same rule
    Declared adapter{{"upscale.level/nvidia.vsr", {"4", "3", "2"}}};   // a fake adapter that cannot apply level 1
    const std::string row = "\"loss\": [{\"type\": \"deband\", \"provider\": \"push.deband\", \"fromTier\": 0, \"toTier\": 1, \"content\": \"drawn\", \"loss\": 0.125, \"source\": \"test row\", \"confidence\": \"measured\"}]";
    Types t2;
    CHECK(parseTypes(Rep(types, "\"loss\": []", row), kBinary, nullptr, t2, err));   // a fake loss row: one scalar + source + confidence
    CHECK_EQ(format(t2), Rep(types, "\"loss\": []", "\"loss\": [\n    " + row.substr(9, row.size() - 10) + "\n  ]"));
    const struct { const char* name; std::string text; const Declared* d; } badT[] = {
        {"types: native not declared by the adapter", types, &adapter},
        {"types: minBinary newer than this build", Rep(types, "\"minBinary\": \"1.0.0\"", "\"minBinary\": \"9.1\""), nullptr},
        {"types: shipped number hold", Rep(types, "\"type\": \"nr.size\", \"spareMs\": \"auto\"", "\"type\": \"nr.size\", \"spareMs\": 1.5"), nullptr},
        {"types: loss row confidence", Rep(Rep(types, "\"loss\": []", row), "\"measured\"", "\"guessed\""), nullptr},
        {"types: unknown requires", Rep(types, "\"requires\": [\"fg.on\"]", "\"requires\": [\"fg.gone\"]"), nullptr},
        {"types: kind", Rep(types, "\"kind\": \"choice\"", "\"kind\": \"maybe\""), nullptr},
    };
    for (auto& b : badT) {
        Types x;
        const bool ok = !b.text.empty() && parseTypes(b.text, kBinary, b.d, x, err);
        logic_test::Report(lt_counts_, !b.text.empty() && !ok && !err.empty() && x.types.empty(), b.name, __FILE__, __LINE__, err);
    }
    Declared full{{"upscale.level/nvidia.vsr", {"4", "3", "2", "1"}}, {"fg.on/push.fg", {"on", "off"}}, {"upscale.method/nvidia.vsr", {"Rtx"}}};
    CHECK(parseTypes(types, kBinary, &full, t2, err));               // the declared set accepts what it declares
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
