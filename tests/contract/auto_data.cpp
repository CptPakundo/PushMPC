// auto_data: the contract of Auto's data part (platform/store/policy_files.h, logic/auto/policy_set.h Build): a folder with types.json and
// policy/<id>.json beside the program gives Auto its types and presets without a new program, whole or not at all; the user's own files
// stay theirs. Every row writes the part's folder into a data root of its own and asks the plan (Decide) what it runs.
#include "logic_test.h"
#include "gpu_cards.h"
#include "logic/auto/step/plan.h"   // Decide, with its words
#include "platform/store/own_root.h"
#include "platform/store/policy_files.h"
#include "platform/store/registry.h"   // LoadSettings, UpdateSettings
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>

namespace {
using namespace pm;
namespace fs = std::filesystem;
using Files = std::vector<policy::File>;

std::string Rep(const std::string& s, const std::string& from, const std::string& to)   // one piece replaced; not there: empty, so the row fails
{
    const size_t p = s.find(from); return p == std::string::npos ? std::string() : s.substr(0, p) + to + s.substr(p + from.size());
}
void Write(const fs::path& dir, const std::string& name, const std::string& bytes) { fs::create_directories(dir); std::ofstream(dir / (name + ".json"), std::ios::binary) << bytes; }
std::string& Of(Files& f, const char* name) { return std::find_if(f.begin(), f.end(), [&](const policy::File& x) { return x.name == name; })->bytes; }
void Drop(Files& f, const char* name) { f.erase(std::find_if(f.begin(), f.end(), [&](const policy::File& x) { return x.name == name; })); }
// the deband on battery, set to Light: what the plan makes of it under a stored preset (the shipped limit drops it, types.json "limits")
bool Deband(const char* preset)
{
    Settings s; s.deband = 1; s.preset = preset;
    Source v; v.w = 1920; v.h = 1080; v.fps = 23.976; v.bppEq = 0.12;
    Display d; d.name = L"auto-data"; d.refreshHz = 119.88; d.width = 3840; d.height = 2160; d.battery = true;
    const Gpu g = test::Family(kRtx50, L"NVIDIA GeForce RTX 5090"); Costs c(FirstCostsOf(g.name, g.family));
    return Decide(s, v, d, c, g).deband;
}
std::string Text(const policy::Set& s) { std::string t = policy::format(s.types); for (const policy::Entry& e : s.entries) t += e.id + (e.listed ? " listed " : " ") + std::to_string(e.menuOrder) + "\n" + policy::format(e.order.policy); return t; }
std::string Limit(const char* level) { return std::string("\"limits\": [{\"type\": \"deband\", \"ceiling\": \"") + level + "\", \"floor\": \"off\", \"when\": {\"battery\": \"Light\"}, \"pins\": true}]"; }
}   // namespace

LOGIC_MODULE(auto_data) {
    const test::OwnRoot mine(L"autodata");
    const fs::path part = policy_files::PartFolder(), user = fs::path(mine.data) / "policy" / "user";
    CHECK(part == fs::path(mine.data) / "auto-data");                  // this run's own folder, never the install's
    Files built; for (const auto& f : policy::builtin::kFiles) built.push_back({ f.id, f.bytes });
    const std::string root = Text(policy::Build({})), head = "\"format\": 1,\n  \"oldest\": 1", visuals = Of(built, "visuals");
    const auto put = [&](const Files& files) { std::error_code ec; fs::remove_all(part, ec); for (const policy::File& f : files) Write(f.name == "types" ? part : part / "policy", f.name, f.bytes); };
    const auto load = [] { policy_files::Load(DataPath(L"policy")); return policy::Current().note; };
    const auto own = [&](const std::string& id, const std::string& limits) { return Rep(Rep(Rep(visuals, "\"id\": \"visuals\"", "\"id\": \"" + id + "\""), "\"readOnly\": true", "\"readOnly\": false"), "\"limits\": []", limits); };
    const auto better = [&] { Files f = built; Of(f, "visuals") = Rep(visuals, "\"limits\": []", Limit("on")); return f; };   // a newer "Prefer visuals": the deband stays on battery

    CHECK(load().empty() && Text(policy::Current()) == root && !Deband("visuals"));   // no folder: the built-in copy, nothing to say
    put(built); CHECK(load().empty() && Text(policy::Current()) == root);             // the same files from the folder: the same set
    put(better()); CHECK(load().empty() && Deband("visuals") && !Deband("smoothness"));   // a changed preset changes the plan
    { Files f = better(); Of(f, "types") = Rep(Of(f, "types"), head, "\"format\": 2,\n  \"oldest\": 1"); put(f); CHECK(load().empty() && Deband("visuals")); }   // a newer format this program still reads

    // a set that does not fit or is not whole: the built-in copy, whole, one sentence with the reason, and the user's file as it was
    const std::string rest = own("rest", "\"limits\": []"), keep = own("keep", Limit("off"));
    Write(user, "rest", rest); Write(user, "keep", keep);
    const std::string with = Text(policy::Build({ { "keep", keep }, { "rest", rest } }));
    const struct { const char* name; std::function<void(Files&)> edit; const char* why; } unfit[] = {
        { "newer", [&](Files& f) { Of(f, "types") = Rep(Of(f, "types"), head, "\"format\": 2,\n  \"oldest\": 2,\n  \"later\": 1"); }, "made for a newer version of this program" },
        { "older", [&](Files& f) { Of(f, "types") = Rep(Of(f, "types"), head, "\"format\": 0,\n  \"oldest\": 0"); }, "made for an older version of this program" },
        { "half: a preset missing", [](Files& f) { Drop(f, "smoothness"); }, "smoothness.json is missing" },
        { "half: no types", [](Files& f) { Drop(f, "types"); }, "types.json is missing" },
        { "half: a file cut off", [](Files& f) { std::string& b = Of(f, "smoothness"); b.resize(b.size() / 2); }, "syntax" },
        { "foreign types", [](Files& f) { Of(f, "types") = "{\"hello\": [1, 2]}"; }, "The value 'format' (in types) must be a whole number" },
        { "foreign preset", [](Files& f) { Of(f, "visuals") = "PK\x03\x04"; }, "bad token" },
        { "another file's preset", [](Files& f) { Of(f, "auto-all") = Of(f, "smoothness"); }, "is not its file name" },
        { "a preset anyone may edit", [](Files& f) { Of(f, "visuals") = Rep(Of(f, "visuals"), "\"readOnly\": true", "\"readOnly\": false"); }, "a shipped preset is read-only" },
        { "an engine word nobody here reads", [](Files& f) { std::string& b = Of(f, "types"); const size_t at = b.find("\"levels\"", b.find("\"id\": \"nr.size\"")), n = b.find("\"native\": \"", at) + 11; b.insert(n, "x"); }, "is not one the adapter declares" },
    };
    for (const auto& u : unfit) {
        Files f = better(); u.edit(f); put(f);
        const std::string note = load();
        const bool ok = Text(policy::Current()) == with && !Deband("visuals") && note.find("Auto uses the presets this program came with") == 0 && note.find(u.why) != std::string::npos
            && LadderOrderReport() == "ok; " + note && policy_files::Bytes(user / "rest.json") == rest && policy_files::Bytes(user / "keep.json") == keep;
        logic_test::Report(lt_counts_, ok, u.name, __FILE__, __LINE__, note);
    }

    // the user's own presets: what one names stays through an update and back, what it leaves out follows the preset it stands on
    put(better()); load(); const bool moved = Deband("rest") && !Deband("keep");
    put(built); load(); const bool back = !Deband("rest") && !Deband("keep");
    logic_test::Report(lt_counts_, moved && back && policy_files::Bytes(user / "keep.json") == keep, "a user's preset through an update and back", __FILE__, __LINE__, std::to_string(moved) + std::to_string(back));
    {   // a person's file keeps its id whatever is shipped under it: a preset of its own, a changed copy, the set's default. The shipped one stays beside it, the default stays the shipped one, and once the file is gone a pick of the shipped one still finds it
        const auto stands = [&](const char* id, const char* on, const char* limit = "off") { return policy::File{ id, Rep(own(id, Limit(limit)), "\"basedOn\": \"visuals\"", "\"basedOn\": \"" + std::string(on) + "\"") }; };
        const auto is = [](const policy::Set& s) { std::string t = s.report.substr(0, 2) + " default " + s.entries[size_t(policy::At(s, ""))].id + ":"; for (const char* id : { "visuals", "smoothness" }) { const int i = policy::At(s, id); const policy::Entry& e = s.entries[size_t(i)]; t += std::string(" ") + (e.user ? "own on " + s.entries[size_t(policy::BaseOf(s, i))].id : "shipped"); } return t; };
        struct Row { const char* what; std::vector<policy::File> files; const char* want; };
        for (const Row& r : { Row{ "none", {}, "ok default visuals: shipped shipped" }, Row{ "on another", { stands("smoothness", "visuals") }, "ok default visuals: shipped own on visuals" },
                              Row{ "a changed copy", { stands("smoothness", "smoothness") }, "ok default visuals: shipped own on smoothness-shipped" }, Row{ "the default's id", { stands("visuals", "smoothness") }, "ok default visuals-shipped: own on smoothness shipped" },
                              Row{ "a changed copy of the default", { stands("visuals", "visuals") }, "ok default visuals-shipped: own on visuals-shipped shipped" }, Row{ "a broken one", { { "visuals", "{" } }, "FA default visuals: shipped shipped" } })
            CHECK_EQ(std::string(r.what) + ": " + is(policy::Build(r.files)), std::string(r.what) + ": " + r.want);
        const policy::Set both = policy::Build({ stands("visuals", "visuals") }), gone = policy::Build({}); std::set<std::string> ids, names; for (const policy::Entry& e : both.entries) { ids.insert(e.id); names.insert(e.name); }
        CHECK(ids.size() == both.entries.size() && names.size() == both.entries.size() && !policy::Find(both, "visuals-shipped")->user && policy::Find(both, "visuals-shipped")->listed && policy::At(gone, "visuals-shipped") == policy::At(gone, "visuals"));
    }
    {   // a preset only the part brings never takes the place of the user's own of that id; without one it is there
        Files f = built; f.push_back({ "keep", Rep(own("keep", Limit("on")), "\"readOnly\": false", "\"readOnly\": true") }); f.push_back({ "extra", Rep(own("extra", Limit("on")), "\"readOnly\": false", "\"readOnly\": true") }); put(f);
        const std::string note = load(); const policy::Entry* k = policy::Find(policy::Current(), "keep");
        logic_test::Report(lt_counts_, note.empty() && k && k->user && k->err.empty() && !Deband("keep") && Deband("extra"), "a user's preset keeps its id", __FILE__, __LINE__, policy::Current().report);
    }
    {   // a preset written for a newer format, after going back: not read, and its place is taken by the one it stands on
        Write(user, "later", Rep(Rep(own("later", "\"limits\": []"), "\"format\": 1", "\"format\": 2"), "\"basedOn\": \"visuals\"", "\"basedOn\": \"smoothness\""));
        put(built); load();
        logic_test::Report(lt_counts_, policy::IdOf(policy::Resolve("later")) == "smoothness", "a newer preset after going back", __FILE__, __LINE__, policy::Current().report);
    }
    {   // the one writer judges a preset by the set in effect: a number only the part's types know
        Files f = built; const std::string was = "\"numbers\": [\n    ";
        Of(f, "types") = Rep(Of(f, "types"), was, was + "{\"name\": \"later\", \"label\": \"L\", \"tip\": \"T\", \"unit\": \"x\", \"min\": 0, \"max\": 9, \"value\": 1, \"confidence\": \"seed\", \"source\": \"test\"},\n    "); put(f);
        const std::string n = Rep(own("num", "\"limits\": []"), "\"holds\": []", "\"holds\": [],\n  \"numbers\": [{\"name\": \"later\", \"value\": 2}]");
        const std::string err = policy_files::Save(DataPath(L"policy"), n).err; put(built); const std::string without = policy_files::Save(DataPath(L"policy"), n).err;
        logic_test::Report(lt_counts_, err.empty() && without.find("'later'") != std::string::npos, "a save is judged by the part's types", __FILE__, __LINE__, err + " | " + without);
    }
    {   // the shipped default changes: who never picked gets the new one, who picked the old one by hand keeps it; no pick is not stored, and "Restore defaults" goes back to it
        Files f = built; Of(f, "types") = Rep(Of(f, "types"), "\"defaultPolicy\": \"visuals\"", "\"defaultPolicy\": \"smoothness\"");
        const auto runs = [] { const Settings now = LoadSettings(); return policy::IdOf(policy::Resolve(now.preset)) + "/" + policy::NoPick().label; };
        const auto change = [&](const char* to) { UpdateSettings([&](Settings& s) { s.preset = to; s.deband = s.deband == 1 ? 0 : 1; }); std::string is = "gone"; stored::Write(LoadSettings(), [&](const char* k, const stored::Value& v) { if (!strcmp(k, "AutoPreset")) is = stored::Bytes(v.text); }, [](const char*) {}); return is; };
        std::string got; for (const char* pick : { "", "visuals", "" }) { got += change(pick) + " "; put(built); got += runs() + " "; put(f); got += runs() + "; "; }
        logic_test::Report(lt_counts_, got == "gone visuals/Auto (Prefer visuals) smoothness/Auto (Prefer smoothness); visuals visuals/Auto (Prefer visuals) visuals/Auto (Prefer smoothness); gone visuals/Auto (Prefer visuals) smoothness/Auto (Prefer smoothness); ", "a changed default reaches who never picked", __FILE__, __LINE__, got);
        put(built); load();
    }
    // the settings loaders' step sees an updated folder, no restart
    put(built); policy_files::Bind(); const bool before = Deband("visuals"); put(better()); policy_files::Bind(); const bool after = Deband("visuals");
    logic_test::Report(lt_counts_, !before && after, "an update reaches the next settings load", __FILE__, __LINE__, std::to_string(before) + std::to_string(after));
    policy::Install(policy::Build({}));
}
