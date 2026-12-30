// policy: contract of logic/auto/policy.h (P1). The embedded built-ins (schema/auto via gen.js) parse, validate and are
// stored in canonical form; parse -> format -> parse is stable; an unknown type id is kept; every validation failure
// class rejects the WHOLE file (nothing half-read). The evaluator (nextDown / nextUp / fill) has ONE table against the live
// ladder and the spec rules (a15e). Tool: logic_test --tool policy_format <out> <policy> <types> (or <out>
// <types>) writes the canonical form, for editing the built-ins.
#include "logic_test.h"
#include "engines/grain/asked.h"
#include "logic/auto/decide_text.h"
#include "logic/auto/pick.h"
#include "logic/auto/policy.h"
#include "logic/auto/policy_builtin.h"
#include "logic/auto/policy_set.h"   // S13: Listed, InstallDefault
#include "logic/settings/eabi_rules.h"
#include <filesystem>
#include <format>
#include <fstream>
#include <sstream>

namespace {
using namespace pm::policy;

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
    CHECK(parseTypes(types, nullptr, T, err));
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
    CHECK_EQ(presets, 2);

    // ---- an unknown type id (written by a newer build) is kept and round-trips; a user copy may hold a number
    const std::string vis = Builtin("visuals");
    Policy p;
    const std::string fut = Rep(vis, "\"down\": [\n    ", "\"down\": [\n    {\"block\": \"future.kind\"},\n    ");
    CHECK(parsePolicy(fut, T, p, err));
    CHECK_EQ(format(p), fut);
    {   // ... and so is one an older version had, wherever a person's own file names it (guard.flow stood in every shipped preset): it loads without a word, is written back as it was,
        // and Auto walks as by the same file without it (it plans so too: plan_grid)
        const std::string mine = Rep(vis, "\"readOnly\": true", "\"readOnly\": false"), gone = "{\"block\": \"guard.flow\"}";
        std::string old = Rep(mine, "\"lineart.hold\", \"upscale.method\"", "\"lineart.hold\", \"guard.flow\", \"upscale.method\"");
        old = Rep(old, "    {\"block\": \"deband\"}\n  ],\n  \"down\": [\n", "    {\"block\": \"deband\"},\n    " + gone + "\n  ],\n  \"down\": [\n    {\"auto\": [\"guard.flow\"]},\n");
        old = Rep(old, "\"limits\": []", "\"limits\": [\n    {\"type\": \"guard.flow\", \"ceiling\": \"off\", \"floor\": \"off\"}\n  ]");
        old = Rep(old, "\"holds\": []", "\"holds\": [\n    {\"type\": \"guard.flow\", \"spareMs\": 2}\n  ]");
        const pm::LadderOrder with = pm::LadderOrderParse(types, old), without = pm::LadderOrderParse(types, mine);
        CHECK(!T.find("guard.flow") && with.ok && with.err.empty() && with.unread.empty() && format(with.policy) == old);
        const auto walk = [](const pm::LadderOrder& o) { std::string s; for (const pm::LadderRung& r : o.rungs) s += r.type + " "; return s + std::to_string(o.states.size()); };
        CHECK_EQ(walk(with), walk(without));
        // up and explicit steps too
        const std::string up = Rep(old, "\"up\": \"mirror\"", "\"up\": [{\"step\": \"guard.flow\", \"from\": 0, \"to\": 1}, {\"block\": \"upscale.anime\"}, {\"block\": \"fg.on\"}, {\"block\": \"fg.multiplier\"}, {\"block\": \"nr.size\"}, {\"block\": \"deband\"}, {\"block\": \"upscale.level\"}]");
        const pm::LadderOrder ups = pm::LadderOrderParse(types, up); CHECK_EQ(ups.err + ups.unread, std::string()); CHECK(ups.ok);
    }
    const std::string user = Rep(Rep(vis, "\"readOnly\": true", "\"readOnly\": false"), "\"holds\": []", "\"holds\": [\n    {\"type\": \"nr.size\", \"spareMs\": 2.25}\n  ]");
    CHECK(parsePolicy(user, T, p, err));
    CHECK_EQ(format(p), user);
    // a15/a16, F8-2: Auto's provider order: the shipped default by facts; a policy's own row ranks the providers it names (in any entry),
    // the default row's others follow in its order (a user copy's order never drops one by omission); a family its row does not name: the shipped one
    const Facts rtx{ { "family", "kRtx50" }, { "animation", "false" } }; const auto seq = [&](const Facts& f) { std::string s; for (const OrderEntry* e : order(p, "fg.method", f)) s += (s.empty() ? "" : " ") + e->provider; return s; };
    const std::string shipped = "nvidia.vfg intel.xefg nvidia.dlssg push.flow intel.vpl helix.fg nvidia.nvof amd.fsrfg amd.frc";
    CHECK_EQ(seq(rtx), shipped);
    const std::string own = Rep(user, "\n}\n", ",\n  \"orders\": [\n    {\"type\": \"fg.method\", \"when\": {\"family\": \"kRtx50\"}, \"order\": [\"push.flow\", {\"provider\": \"nvidia.dlssg\", \"when\": {\"animation\": true}}, \"nvidia.vfg\"]}\n  ]\n}\n");
    CHECK(parsePolicy(own, T, p, err) && format(p) == own && seq(rtx) == "push.flow nvidia.vfg intel.xefg intel.vpl helix.fg nvidia.nvof amd.fsrfg amd.frc" &&   // DLSS-G: named under a "when" that fails here = left out, though the shipped row has it
        seq({ { "family", "kIntel" } }) == shipped);
    const std::string userUp = Rep(vis, "\"up\": \"mirror\"", "\"up\": [{\"step\": \"upscale.level\", \"from\": 2, \"to\": 3}, {\"step\": \"upscale.level\", \"from\": 0, \"to\": 1}]");
    CHECK(parsePolicy(userUp, T, p, err) && !p.upMirror && p.up.size() == 2);   // an explicit coming-back list
    Policy q;
    CHECK(parsePolicy(format(p), T, q, err) && format(q) == format(p));
    CHECK(T.providerOf("lmxxf.nr") == "push.nr" && T.providerOf("redduke.nr") == "push.nr" && T.providerOf("nvidia.vfg") == "nvidia.vfg" && T.providerOf("amd.frx").empty());   // an engine part's method ids

    // ---- S13 (policy_set.h): the menus offer the policies meant for users (the data's "listed"); a reader's default install never
    // replaces a set a loader installed
    {
        // S25 (ruling S24-1): the menus' order is data: each file's "menuOrder" (unset: types' defaultMenuOrder), ties by name, then id
        const auto ids = [] { std::string s; for (const Entry* e : Listed()) s += (s.empty() ? "" : " ") + e->id; return s; };
        Install(Build({}));
        const std::string builtins = ids();
        const auto mk = [&](const std::string& id, const std::string& name, const std::string& order) { return File{ id, Rep(Rep(Rep(Rep(vis, "\"id\": \"visuals\"", "\"id\": \"" + id + "\""),
            "\"name\": \"Prefer visuals\"", "\"name\": \"" + name + "\""), "\"readOnly\": true", "\"readOnly\": false"), "  \"menuOrder\": 10,\n", order) }; };
        Install(Build({ mk("aa", "Zz", ""), mk("mine", "Mine", "  \"menuOrder\": 15,\n"), mk("zz", "Aa", "") }));
        const std::string menu = ids();
        std::printf("  policy: S25 built-ins: %s\n  policy: S25 menu order: %s\n", builtins.c_str(), menu.c_str());
        CHECK(builtins == "visuals smoothness" && menu == "visuals mine smoothness zz aa");
        Install(Build({}));
        const Set& user = Install(Build({ { "mine", Rep(Rep(vis, "\"id\": \"visuals\"", "\"id\": \"mine\""), "\"readOnly\": true", "\"readOnly\": false") } }));
        InstallDefault();
        const bool kept = &Current() == &user && Find(Current(), "mine") && Find(Current(), "mine")->err.empty();
        // S21 (AUDIT-26 F6): past a handle's 64 policies each extra file is rejected on its own, never the whole set: the set
        // installs, the last file that fits loads, the next is "(not loaded)" and resolves to an entry a handle can hold
        // S22: each file named after itself, so the label shows the file's own name, not the fallback's ("Prefer visuals")
        std::vector<File> many; for (int i = 0; i <= int(kMaxEntries); ++i) { const std::string m = "m" + std::to_string(i);
            many.push_back({ m, Rep(Rep(Rep(vis, "\"id\": \"visuals\"", "\"id\": \"" + m + "\""), "\"name\": \"Prefer visuals\"", "\"name\": \"" + m + "\""), "\"readOnly\": true", "\"readOnly\": false") }); }
        const Set& over = Install(Build(many));
        const size_t fit = kMaxEntries - (over.entries.size() - many.size()) - 1;   // the last file whose entry index is kMaxEntries - 1
        const Entry* last = Find(over, "m" + std::to_string(fit)), *next = Find(over, "m" + std::to_string(fit + 1));
        std::string nextLabel; for (const MenuItem& m : Menu()) if (m.e == next) nextLabel = m.label;
        const Entry* ran = EntryOf(Resolve(next ? next->id : ""));
        const bool S21_perFile = &Current() == &over && last && last->err.empty() && next && !next->err.empty() && nextLabel == next->name + " (not loaded)"
            && ran && size_t(ran - over.entries.data()) < kMaxEntries && ran->err.empty();
        std::printf("  policy: S21 65 files: set in effect %d, %s %s, %s label \"%s\" -> runs %s\n", int(&Current() == &over), last ? last->id.c_str() : "-",
            last && last->err.empty() ? "loads" : "NOT LOADED", next ? next->id.c_str() : "-", nextLabel.c_str(), ran ? ran->id.c_str() : "-");
        CHECK(S21_perFile);
        // S19 (F-c): an id neither loaded nor based on a loaded one resolves to the set's declared default; S23 (F5): the handle seed is
        // that default too, not a name in code
        { Set d = Build({}); d.def = "smoothness"; Install(std::move(d)); }
        const std::string S19_default = IdOf(Resolve("no-such-policy")), S23_default = IdOf(Default());
        CHECK(S19_default + " " + S23_default == "smoothness smoothness");
        // B8d: a handle no set holds and an entry that did not parse plan with the set's default (preset data), never a share of 0
        { const Set& b = Install(Build({ { "bad", "{" } })); const Ref bad{ (b.gen << kIndexBits) | uint32_t(Find(b, "bad") - b.entries.data()) };
          CHECK(NumberOf(OrderOf(Ref{ 0xFFFFu }).policy, Num::Share) > 0 && NumberOf(OrderOf(bad).policy, Num::Share) > 0); }
        Install(Build({}));
        {   // S23 (S20's refusal): past kMaxSets sets a reload is refused: the set in effect stays and the start report names it
            Registry& g = Reg(); const Set* was = &Current(); const uint32_t n = g.n; g.n = kMaxSets;
            const std::string got = Install(Build({})).report, start = pm::LadderOrderReport();
            const bool S23_refused = got.rfind("REFUSED reload", 0) == 0 && &Current() == was && start.find(got) != std::string::npos;
            g.n = n;
            if (!S23_refused) std::printf("  policy: S23 refused: %s | %s\n", got.c_str(), start.c_str());
            CHECK(S23_refused);
            Install(Build({}));
        }
        if (!kept) std::printf("  policy: S13 default install replaced the user set\n");
        CHECK(kept);
    }
    {   // F30-1, the one merge (Owner): a user preset's own file first, then the preset its basedOn names, down to the shipped defaults
        const auto file = [](const std::string& id, const char* from, const std::string& on, const std::vector<std::pair<std::string, std::string>>& edits) {
            const std::string f = from; std::string b = Rep(Rep(Rep(Builtin(from), "\"id\": \"" + f + "\"", "\"id\": \"" + id + "\""), "\"basedOn\": \"" + f + "\"", "\"basedOn\": \"" + on + "\""), "\"readOnly\": true", "\"readOnly\": false");
            for (auto& [a, z] : edits) b = Rep(b, a, z);
            return File{ id, b }; };
        const std::pair<std::string, std::string> noMult{ "    {\"block\": \"fg.multiplier\"},\n", "" }, off{ "\n}\n", ",\n  \"autoOff\": [\"holdUnexplained\"]\n}\n" },
            flow{ "\n}\n", ",\n  \"orders\": [\n    {\"type\": \"fg.method\", \"order\": [\"push.flow\"]}\n  ]\n}\n" };
        const File part = file("part", "visuals", "visuals", { noMult, off });   // the start list omits a setting, autoOff names one
        const Set& set = Install(Build({ part, file("smo", "smoothness", "smoothness", { noMult }), file("sub", "visuals", "up", { noMult }), file("up", "smoothness", "smoothness", { flow, off }),
            file("gone", "visuals", "no-such", { noMult }), file("k1", "visuals", "k2", {}), file("k2", "visuals", "k1", { off }) }));
        CHECK_EQ(set.report, std::string("ok"));
        const auto first = [](const char* id, const char* a, const char* b) { const std::vector<std::string> l = pm::pick::BlocksOf(OrderOf(id).policy); return std::find(l.begin(), l.end(), a) < std::find(l.begin(), l.end(), b); };
        const auto popIn = [](const char* id) { return AutoOn(OrderOf(id).policy, "holdUnexplained"); };
        CHECK(first("smo", "fg.multiplier", "fg.quality") && first("smo", "fg.quality", "deband"));   // an omitted setting: the shipped preset's answer; two named ones: the file's
        CHECK(first("sub", "fg.multiplier", "fg.quality") && !popIn("sub") && order(OrderOf("sub").policy, "fg.method", rtx).front()->provider == "push.flow");   // based on a user preset: all it resolves to
        CHECK(first("gone", "fg.multiplier", "deband") && first("gone", "fg.quality", "fg.multiplier") && popIn("gone"));   // a basedOn nobody has: the set's default
        CHECK(popIn("k1") && !popIn("k2"));                          // two presets based on each other: each on the default
        CHECK_EQ(format(OrderOf("part").policy), part.bytes);        // what the file does not name is never written into it
        CHECK(parsePolicy(format(OrderOf("part").policy), T, q, err) && format(q) == part.bytes);
        // a name nobody knows in autoOn / autoOff is said in the words of an unknown key, in the report and the menu's tip; the file loads, its
        // known names count (an older name too), and the unknown one is kept for the build that knows it
        const Set& typo = Install(Build({ file("typo", "visuals", "visuals", { { "\n}\n", ",\n  \"autoOn\": [\"holdTransients\", \"holdTransient\"],\n  \"autoOff\": [\"signHold\", \"popIn\"]\n}\n" } }) }));
        const std::string say = "The value 'holdTransient' (in autoOn) is not one this file can hold; The value 'popIn' (in autoOff) is not one this file can hold";
        CHECK_EQ(typo.report, "ok; typo: " + say);
        CHECK_EQ(ItemOf(Find(typo, "typo")).tip, "Prefer visuals: " + say + ".");
        const Policy& kept = OrderOf("typo").policy;
        CHECK(IdOf(Resolve("typo")) == "typo" && AutoOn(kept, "holdTransients") && !AutoOn(kept, "lineart.hold", { { "drawn", "hand" } }) && AutoOn(kept, "holdUnexplained"));
        CHECK(format(kept).find("\"holdTransient\"") != std::string::npos && format(kept).find("\"popIn\"") != std::string::npos);
        const auto says = [](const Policy& p, const char* n) { const auto s = AutoSays(p, n); return std::string(!s ? "by video" : *s ? "on" : "off"); };   // the page's Auto word
        CHECK_EQ(says(kept, "holdTransients") + ", " + says(kept, "lineart.hold") + ", " + says(kept, "lineArt") + ", " + says(OrderOf("visuals").policy, "lineart.hold"), std::string("on, off, off, by video"));
        {   // a preset that is no longer shipped, as somebody's settings or a preset of his may still name it: the default runs, and all else he chose stands
            pm::Settings s; s.preset = "auto-all"; s.smoother = 3; s.grainRemoval = 1; s.fgQuality = pm::FgQuality::High; const pm::Settings was = s;
            const Set& own = Install(Build({ file("his", "smoothness", "auto-all", { noMult }) })); const pm::Choice c = pm::Decide(s, {}, {}, {}, {}); pm::Settings d = s; d.preset = own.def; const pm::Choice same = pm::Decide(d, {}, {}, {}, {});
            CHECK(IdOf(Resolve(s.preset)) == own.def && own.def == "visuals" && s == was && c.multiplier == same.multiplier && c.grainRemoval == same.grainRemoval && c.smootherNote == same.smootherNote);
            CHECK(own.report == "ok" && IdOf(Resolve("his")) == "his" && first("his", "fg.quality", "fg.multiplier"));   // what his leaves out: the default's answer
        }
        // grain removal's Auto with a "when": one answer, whoever asks: the core's plan, or an engine that takes the grain out itself
        Install(Build({ file("grain", "visuals", "visuals", { { "\n}\n", ",\n  \"autoOn\": [{\"name\": \"grainRemoval\", \"when\": {\"bitrate\": [\"high\"], \"drawn\": [\"no\", \"cg\"]}}]\n}\n" } }) }));
        std::string said;
        for (const char* preset : { "grain", "visuals" }) for (const int stored : { pm::kAuto, pm::kOff, 1 }) for (const double bpp : { -1.0, 0.1, 0.6 }) for (const int cls : { 0, 1, 2, 3 }) for (const int drawn : { pm::kAuto, 1 }) {
            pm::Settings s; s.preset = preset; s.grainRemoval = stored; s.animation = drawn; pm::Source film; film.bppEq = bpp; film.contentClass = cls; film.contentCg = cls == 2;
            const bool plan = pm::Decide(s, film, {}, {}, {}).grainRemoval != 0, own = pm::grain::Asked(s, film).on, want = stored == 1 || (stored == pm::kAuto && preset[0] == 'g' && bpp > 0.5 && cls != 1 && drawn == pm::kAuto);
            if (plan != want || own != want) said += std::format(" {} {} {:.1f} {} {}: plan {}, own {};", preset, stored, bpp, cls, drawn, plan, own);
        }
        CHECK_MSG(said.empty(), "grain removal on Auto, two answers:%s", said.c_str());
        Install(Build({}));
    }

    // ---- every failure class: whole reject, the result left empty
    const std::string down = "\"down\": [\n    {\"block\": \"upscale.level\"},\n    {\"block\": \"deband\"}";
    const struct { const char* name; std::string text; const char* want; } bad[] = {   // want: the error class it must report
        {"syntax", vis.substr(0, vis.size() / 2), "syntax"},
        {"duplicate key", Rep(vis, "\"readOnly\": true", "\"readOnly\": true, \"readOnly\": true"), "duplicate key"},
        {"bad number", Rep(vis, "\"format\": 1", "\"format\": 1.0.0"), "bad number"},
        {"format version", Rep(vis, "\"format\": 1", "\"format\": 2"), "made for a newer version of this program"},
        {"unknown field", Rep(vis, "\"readOnly\": true", "\"readOnly\": true, \"colour\": \"red\""), "The value 'colour' is not one this file can hold"},
        {"wrong field type", Rep(vis, "\"readOnly\": true", "\"readOnly\": \"yes\""), "must be true or false"},
        {"edge twice", Rep(vis, down, "\"down\": [{\"block\": \"upscale.level\"}, {\"block\": \"upscale.level\"}, {\"block\": \"deband\"}"), "edge listed twice"},
        {"edges out of order", Rep(vis, down, "\"down\": [{\"step\": \"upscale.level\", \"from\": 1, \"to\": 2}, {\"step\": \"upscale.level\", \"from\": 0, \"to\": 1}, {\"block\": \"deband\"}"), "out of order"},
        {"step not one level", Rep(vis, down, "\"down\": [{\"step\": \"upscale.level\", \"from\": 0, \"to\": 2}, {\"block\": \"deband\"}"), "one level down"},
        {"tier beyond levels", Rep(vis, down, "\"down\": [{\"step\": \"upscale.level\", \"from\": 4, \"to\": 5}, {\"block\": \"deband\"}"), "beyond upscale.level"},
        {"requires (down)", Rep(vis, "{\"block\": \"fg.multiplier\"},\n    {\"block\": \"fg.on\"}", "{\"block\": \"fg.on\"},\n    {\"block\": \"fg.multiplier\"}"), "needs fg.on"},
        {"requires (start)", Rep(vis, "{\"block\": \"fg.on\"},\n    {\"block\": \"lineart.hold\"}", "{\"block\": \"lineart.hold\"},\n    {\"block\": \"fg.on\"}"), "needs fg.on"},
        {"floor above ceiling", Rep(vis, "\"limits\": []", "\"limits\": [{\"type\": \"upscale.level\", \"ceiling\": 2, \"floor\": 1}]"), "floor above ceiling"},
        {"a limit's level nobody has", Rep(vis, "\"limits\": []", "\"limits\": [{\"type\": \"fg.multiplier\", \"ceiling\": \"1x\", \"floor\": \"2x\"}]"), "The level '1x' (in limit fg.multiplier) is not one this file can hold"},
        {"limit on a choice", Rep(vis, "\"limits\": []", "\"limits\": [{\"type\": \"fg.method\", \"ceiling\": 0, \"floor\": 1}]"), "levelled settings"},
        {"bad hold", Rep(Rep(vis, "\"readOnly\": true", "\"readOnly\": false"), "\"holds\": []", "\"holds\": [{\"type\": \"nr.size\", \"spareMs\": -1}]"), "spareMs"},
        {"number hold in a built-in", Rep(vis, "\"holds\": []", "\"holds\": [{\"type\": \"nr.size\", \"spareMs\": 2}]"), "a built-in waits"},
        {"plus sign", Rep(vis, "\"format\": 1", "\"format\": +1"), "bad token"},
        {"leading dot", Rep(vis, "\"format\": 1", "\"format\": .5"), "bad token"},
        {"bare e", Rep(vis, "\"format\": 1", "\"format\": e"), "bad token"},
        {"limit twice", Rep(vis, "\"limits\": []", "\"limits\": [{\"type\": \"upscale.level\", \"ceiling\": 0, \"floor\": 1}, {\"type\": \"upscale.level\", \"ceiling\": 1, \"floor\": 2}]"), "limit upscale.level: listed twice"},
        {"hold twice", Rep(Rep(vis, "\"readOnly\": true", "\"readOnly\": false"), "\"holds\": []", "\"holds\": [{\"type\": \"nr.size\", \"spareMs\": 1}, {\"type\": \"nr.size\", \"spareMs\": \"auto\"}]"), "policy hold nr.size: listed twice"},
        {"an Auto switch without its name", Rep(vis, "\"holds\": []", "\"holds\": [],\n  \"autoOn\": [{\"when\": {\"drawn\": \"hand\"}}]"), "The value 'name' (in autoOn) is missing"},
        {"a \"when\" on a switch read without the video", Rep(vis, "\"holds\": []", "\"holds\": [],\n  \"autoOn\": [{\"name\": \"subtitleHold\", \"when\": {\"drawn\": \"hand\"}}]"), "The switch 'subtitleHold' (in autoOn) cannot have a \"when\": Auto sets it without knowing the video"},
        {"a number above its range", Rep(vis, "\"holds\": []", "\"holds\": [],\n  \"numbers\": [{\"name\": \"share\", \"value\": 1.5}]"), "The number 'share' (in numbers) must be 0.01 to 1 (of the time per frame)"},
        {"a number that is not whole", Rep(vis, "\"holds\": []", "\"holds\": [],\n  \"numbers\": [{\"name\": \"cpuMaxHeight\", \"value\": 720.5}]"), "The number 'cpuMaxHeight' (in numbers) must be a whole number, 1 to 16384 (lines)"},
        {"a number nobody reads", Rep(vis, "\"holds\": []", "\"holds\": [],\n  \"numbers\": [{\"name\": \"shares\", \"value\": 0.5}]"), "The number 'shares' (in numbers) is not one this file can hold"},
        {"a number twice", Rep(vis, "\"holds\": []", "\"holds\": [],\n  \"numbers\": [{\"name\": \"share\", \"value\": 0.5}, {\"name\": \"share\", \"value\": 0.6}]"), "The number 'share' (in numbers) is listed twice"},
        {"provider on a levelled setting",Rep(vis, down, "\"down\": [{\"step\": \"upscale.level\", \"from\": \"nvidia.vsr\", \"to\": \"amd.fsr\"}, {\"block\": \"deband\"}"), "takes tiers"},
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
    CHECK(parseTypes(Rep(types, "\"loss\": []", row), nullptr, t2, err));   // a fake loss row: one scalar + source + confidence
    CHECK_EQ(format(t2), Rep(types, "\"loss\": []", "\"loss\": [\n    " + row.substr(9, row.size() - 10) + "\n  ]"));
    const struct { const char* name; std::string text; const Declared* d; const char* want; } badT[] = {
        {"types: native not declared by the adapter", types, &adapter, "not one the adapter declares"},
        {"types: made for a newer reader", Rep(types, "\"format\": 1,\n  \"oldest\": 1", "\"format\": 2,\n  \"oldest\": 2"), nullptr, "made for a newer version of this program"},
        {"types: an older format than any read here", Rep(types, "\"format\": 1,\n  \"oldest\": 1", "\"format\": 0,\n  \"oldest\": 0"), nullptr, "made for an older version of this program"},
        {"types: a range upside down", Rep(types, "\"oldest\": 1", "\"oldest\": 2"), nullptr, "The value 'oldest' is above the format"},
        {"types: shipped number hold", Rep(types, "\"type\": \"fg.quality\", \"spareMs\": \"auto\"", "\"type\": \"fg.quality\", \"spareMs\": 1.5"), nullptr, "shipped holds"},
        {"types: loss row confidence", Rep(Rep(types, "\"loss\": []", row), "\"measured\"", "\"guessed\""), nullptr, "confidence must"},
        {"types: unknown requires", Rep(types, "\"requires\": [\"fg.on\"]", "\"requires\": [\"fg.gone\"]"), nullptr, "requires unknown type"},
        {"types: hold twice", Rep(types, "\"holds\": [\n    ", "\"holds\": [\n    {\"type\": \"fg.quality\", \"spareMs\": \"auto\", \"source\": \"twice\"},\n    "), nullptr, "types hold fg.quality: listed twice"},
        {"types: a rank row the code reads is missing", Rep(types, "{\"type\": \"upscale.anime\", \"note\"", "{\"type\": \"upscale.anima\", \"note\""), nullptr, "The value 'upscale.anime' (in ranks) is missing"},
        {"types: a number the code reads is missing", Rep(types, "{\"name\": \"share\"", "{\"name\": \"shares\""), nullptr, "The number 'share' (in numbers) is missing"},
        {"types: kind", Rep(types, "\"kind\": \"choice\"", "\"kind\": \"maybe\""), nullptr, "kind must"},
    };
    for (auto& b : badT) {
        Types x;
        const bool ok = !b.text.empty() && parseTypes(b.text, b.d, x, err);
        logic_test::Report(lt_counts_, !b.text.empty() && !ok && err.find(b.want) != std::string::npos && x.types.empty(), b.name, __FILE__, __LINE__, err);
    }
    Declared full{{"upscale.level/nvidia.vsr", {"4", "3", "2", "1"}}, {"fg.on/push.fg", {"on", "off"}}, {"upscale.method/nvidia.vsr", {"Rtx"}}};
    CHECK(parseTypes(types, &full, t2, err));               // the declared set accepts what it declares

    // ---- the switch choice types (patches/engine/sources.json switch rows; E-ABI EXT_IMPL_PICK): one row per type. types.json
    // is the one home of the order (the slot's providers in the file's order: tests/contract/core_wire.cpp, through the generated wire rows), and Auto (0, bit set or
    // absent) resolves to the first = the shipped pick (today: PushFPS lock, PushFPS overlay, PushFlow, PushFPS NIS, the same maker's motion)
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
            const ea::GraphPicks in = ea::PicksRun(res, s.implPick, {true, true, ea::PushSubtitlesWanted(res, true, false), true, veyraRife, true, veyraNis, true}),
                                 out = ea::PicksRun(res, s.implPick, {false, false, false, false, veyraRife, false, veyraNis, false}),
                                 sign = ea::PicksRun(res, s.implPick, {true, true, ea::PushSubtitlesWanted(res, true, true), true, veyraRife, false, veyraNis, true});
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
                        {ea::Impl::Rife, "push.flow", 2, 3}, {ea::Impl::Nis, "pushfps.nis", 2, 3}, {ea::Impl::Motion, "push.motion-same", 4, 15}};
    for (const Row& r : rows) {
        const ea::ImplSlot& slot = ea::kImplSlots[size_t(r.slot)];
        CHECK_EQ(rowFails(T, slot, r.slot, r.autoPick, r.count, r.autoRuns), 0);
        CHECK_EQ(rowFails(T, slot, r.slot, r.autoPick, r.count, r.autoRuns ^ 2u), 5);   // the Auto gate: a wrong expectation fails
        // sensitivity: the code table's first two providers swapped -> the first option is not today's pick
        ea::ImplSlot badSlot = slot;
        std::swap(badSlot.providers[0], badSlot.providers[1]);
        CHECK_EQ(rowFails(T, badSlot, r.slot, r.autoPick, r.count, r.autoRuns), 3);
    }

    // ---- a15e / a15d: the evaluator's ONE table over the three built-ins (design notes-dr-a15d). fg.multiplier's context levels
    // are the running graph's live list [k, the half-step] (no half = one entry); rung 2, the 2X midpoints and none are stepper
    // mechanisms (step/ladder.h; step_cost.cpp's ladder rows), not policy edges. facts = the caller's limits now (pins, no path).
    using pm::costs::Estimate; using pm::costs::Confidence;
    const Effective known = [](const Edge&) { return Estimate{ 1.0, 1.0, Confidence::Measured }; };
    const Limit fgOnFact{ "fg.on", 0, 0 };   // mid-video the adapter offers no fg.on edge (a fact, a15d 2)
    auto st = [&](int levels, bool bottom, std::vector<Limit> facts) {   // the per-frame types at their floor (bottom) or the top
        State s; s.levels["fg.multiplier"] = levels; s.tier["fg.multiplier"] = 0; s.tier["fg.on"] = 0; s.facts = std::move(facts);
        for (const char* id : { "upscale.anime", "upscale.level", "deband", "nr.size" }) s.tier[id] = bottom ? int(T.find(id)->impls.front().levels.size()) - 1 : 0;
        return s;
    };
    auto same = [](const Edge& a, const Edge& b) { return a.set() && a.type == b.type && a.from == b.from && a.to == b.to; };
    auto took = [](State s, const Answer& a) { if (a.edge.set()) s.tier[a.edge.type] = a.edge.to; return s; };
    const Edge halfEdge{ "fg.multiplier", 0, 1 };
    int presetsRun = 0, rowsOk = 0, rowsRun = 0;
    for (auto& f : builtin::kFiles) {
        if (std::string(f.id) == "types") continue;
        Policy P; CHECK(parsePolicy(f.bytes, T, P, err));
        ++presetsRun;
        auto row = [&](const char* name, bool ok) { CHECK(ok); ++rowsRun; rowsOk += ok; if (!ok) std::printf("policy table %s / %s: FAIL\n", f.id, name); };
        // a. [k, half], fg.on fact-limited, per-frame types at the floor: the half (the live ladder's first rung without a fast
        //    model), then nothing left to give up (the stepper's admission levels 2X / none take over)
        const State a0 = st(2, true, { fgOnFact });
        const Answer a1 = nextDown(T, P, a0, known), a2 = nextDown(T, P, took(a0, a1), known);
        row("a", same(a1.edge, halfEdge) && !a2.edge.set() && a2.why == "nothing left to give up");
        // b. a pin fact on fg.multiplier (Auto does not own it) or a graph without the half (one live entry): no multiplier edge
        row("b", !nextDown(T, P, st(2, true, { fgOnFact, { "fg.multiplier", 0, 0 } }), known).edge.set() && !nextDown(T, P, st(1, true, { fgOnFact }), known).edge.set());
        // c. a pin fact on fg.quality changes nothing in a (rung 2 is no edge; fg.quality is in no built-in down list)
        row("c", same(nextDown(T, P, st(2, true, { fgOnFact, { "fg.quality", 0, 0 } }), known).edge, halfEdge));
        // d. nr.size held at its tier by a fact (the ladder has no NR size code): deband, then the half (today's mid-video order)
        State d0 = st(2, true, { fgOnFact, { "nr.size", 0, 0 } }); d0.tier["deband"] = 0; d0.tier["nr.size"] = 0;
        const Answer d1 = nextDown(T, P, d0, known);
        row("d", same(d1.edge, { "deband", 0, 1 }) && same(nextDown(T, P, took(d0, d1), known).edge, halfEdge));
        // e. non-effective pass-through (P809 0 -> 5): both upscalers save nothing measured, deband saves -> deband; what stands in front of it is named
        std::vector<Segment> flat; for (const Segment& g : P.down) if (g.kind == Segment::Auto) flat.insert(flat.end(), g.members.begin(), g.members.end()); else flat.push_back(g);
        const bool animeFirst = flat.front().type == "upscale.anime";
        const Effective upscalers0 = [](const Edge& e) { return Estimate{ e.type.rfind("upscale.", 0) == 0 ? 0.0 : 1.0, 1.0, Confidence::Measured }; };
        const Answer e1 = nextDown(T, P, st(2, false, { fgOnFact }), upscalers0);
        row("e", same(e1.edge, { "deband", 0, 1 }) && (e1.why.find("Anime upscaler saves nothing") != std::string::npos) == animeFirst && e1.why.find("Upscaling level saves nothing") != std::string::npos);
        // f. upscale.level running at "2" (P801: the cumulative cap is the running tier): the next down edge is 2 -> 1
        State f0 = st(2, false, { fgOnFact }); f0.tier["upscale.anime"] = 1; f0.tier["upscale.level"] = 2;
        const Answer f1 = nextDown(T, P, f0, known);
        row("f", same(f1.edge, { "upscale.level", 2, 3 }) && f1.why == "Upscaling level: 2 -> 1");
        // g. a taken ceiling: upscale.level at "2", nothing taken (ceiling fact = its tier): no up edge; and the tightest of the
        //    policy's limits and the facts wins (limit ceiling 2, fact ceiling 1: still none)
        State g0 = st(2, false, {}); g0.tier["upscale.level"] = 2; g0.facts = { Limit{ "upscale.level", 2, 3 } };
        const bool g1 = !nextUp(T, P, g0, known).edge.set();
        Policy lim = P; lim.limits.push_back({ "upscale.level", 2, 3 }); g0.facts = { Limit{ "upscale.level", 1, 3 } };
        row("g", g1 && !nextUp(T, lim, g0, known).edge.set());
        // h. a preset's highest level, named by its id, leaves the walk its next step down and none back above it, for every levelled type: a
        //    "context" type's id stands in the full list, the state's levels are the running graph's own two (a most of 4x keeps the half)
        std::string held;
        for (const Type& t : T.types) if (t.kind == "ordinal") {
            const auto& l = t.impls.front().levels; const bool screen = t.impls.front().contextLevels; const size_t top = screen ? 12 : l.size() - 2;
            Policy cap; const std::string file = Rep(f.bytes, "\"limits\": []", "\"limits\": [{\"type\": \"" + t.id + "\", \"ceiling\": \"" + l[top].id + "\", \"floor\": \"" + l.back().id + "\"}]");
            if (!parsePolicy(file, T, cap, err)) { held += " " + t.id + ": " + err; continue; }
            cap.down = { Segment{ Segment::Block, t.id } }; const int at = screen ? 0 : int(top);
            State s1; s1.levels[t.id] = 2; s1.tier[t.id] = at;
            if (!same(nextDown(T, cap, s1, known).edge, { t.id, at, at + 1 }) || nextUp(T, cap, s1, known).edge.set()) held += " " + t.id;
        }
        row(("h" + held).c_str(), held.empty());
        // rules rows (spec notes-p4 A): everything at the top
        const State top = st(2, false, {}); const Segment& head = P.down.front(); const Edge first{ head.kind == Segment::Auto ? head.members.front().type : head.type, 0, 1 };   // the head of this preset's own list
        CHECK(same(nextDown(T, P, top, [](const Edge&) { return Estimate{}; }).edge, first));   // no measurement yet: taken
        Policy fut = P; fut.down.insert(fut.down.begin(), Segment{ Segment::Block, "future.kind" });   // an unknown id is skipped
        CHECK(same(nextDown(T, fut, top, known).edge, first));
        // down to the bottom, then back up: every edge once, motion.source never, the same state again
        State s = top; int downs = 0, ups = 0; bool motion = false;
        for (Answer d = nextDown(T, P, s, known); d.edge.set() && downs < 50; d = nextDown(T, P, s, known)) { s.tier[d.edge.type] = d.edge.to; ++downs; motion |= d.edge.type == "motion.source"; }
        CHECK_EQ(downs, 9);                                           // anime 1 + level 3 + deband 1 + NR size 2 + multiplier 1 + FG 1
        CHECK(!motion && nextDown(T, P, s, known).why == "nothing left to give up");
        const State bottom = s;
        for (Answer u = nextUp(T, P, s, known); u.edge.set() && ups < 50; u = nextUp(T, P, s, known)) { s.tier[u.edge.type] = u.edge.to; ++ups; }
        CHECK_EQ(ups, 9);
        for (auto& [id, t] : top.tier) CHECK_EQ(s.tier[id], t);
        // fill: the start order (protected most first) while the cost fits, to a fixed point; FG comes back first in both
        const State f2 = fill(T, P, bottom, 2.5, known);
        int moved = 0; for (auto& [id, t] : bottom.tier) moved += t - (f2.tier.count(id) ? f2.tier.at(id) : 0);
        CHECK_EQ(moved, 2);
        CHECK_EQ(f2.tier.at("fg.on"), 0);
        const State all = fill(T, P, bottom, 100.0, known);
        for (auto& [id, t] : top.tier) CHECK_EQ(all.tier.at(id), t);
        CHECK(fill(T, P, all, 100.0, known).tier == all.tier);       // a fixed point
        CHECK(fill(T, P, bottom, 100.0, [](const Edge&) { return Estimate{}; }).tier == bottom.tier);   // no cost known: nothing taken (Standard 6)
    }
    CHECK_EQ(presetsRun, 2);
    std::printf("policy table: %d of %d rows a-g green over %d built-ins\n", rowsOk, rowsRun, presetsRun);
}

LOGIC_TOOL(policy_format) {   // writes the file itself (byte-exact LF; stdout is text mode on Windows)
    if (argc < 2) { std::printf("usage: policy_format <out> <types.json> | <out> <policy.json> <types.json>\n"); return 2; }
    Types T; std::string err;
    if (!parseTypes(ReadFile(argc > 2 ? argv[2] : argv[1]), nullptr, T, err)) { std::printf("types: %s\n", err.c_str()); return 1; }
    std::string s = format(T);
    if (argc > 2) {
        Policy p;
        if (!parsePolicy(ReadFile(argv[1]), T, p, err)) { std::printf("policy: %s\n", err.c_str()); return 1; }
        s = format(p);
    }
    std::ofstream(argv[0], std::ios::binary) << s;
    return 0;
}

LOGIC_TOOL(policy_numbers) {   // a user preset file as the planner reads it (tests/app_host_test.js: what the app's page wrote): the preset's name, then each number
    if (argc < 1) { std::printf("usage: policy_numbers <policy.json>\n"); return 2; }
    const std::string id = std::filesystem::path(argv[0]).stem().string();
    const Set& s = Install(Build({ { id, ReadFile(argv[0]) } }));
    const Entry* e = Find(s, id); if (!e || !e->err.empty()) { std::printf("%s\n", s.report.c_str()); return 1; }
    std::printf("%s", e->name.c_str());
    for (size_t i = 0; i < std::size(kNumbers); ++i) std::printf(" %s=%g", kNumbers[i], NumberOf(id, Num(i)));
    std::printf("\n"); return 0;
}
