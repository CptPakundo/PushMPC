// Module "components": contract of the component manager's engine (logic/components/components.h) on a temp root: the install-state
// store's one writer (.new -> file, previous kept as .bak), the provisioning plan read back through it, and the plan as Setup reads
// it (PlanJson, the updater's --components plan --json; AdapterFacts its --gpu), and the operations' executor (operations.h) with a
// file:// fixture. No registry, no LOCALAPPDATA, no install folder, no network.
#include "logic_test.h"
#include "../../logic/components/operations.h"
#include <chrono>
#include <cstring>
#include <fstream>
#include <sstream>

using namespace pm::components;

namespace {
std::string ReadFile(const fs::path& p) { std::ifstream s(p, std::ios::binary); std::stringstream b; b << s.rdbuf(); return s ? b.str() : "-"; }
Facts Adapter(const wchar_t* g, const char* package, const char* off) {
    Facts f; f.package = package; AdapterFacts(g, f);
    if (*off) f.unlocksOff.emplace_back(off);
    return f;
}
std::string Ids(const std::vector<Action>& v) {
    std::string s;
    for (const Action& a : v) s += (s.empty() ? "" : " ") + std::string(kCatalogue[a.row].id);
    return s;
}
}  // namespace

LOGIC_MODULE(components)
{
    const fs::path root = fs::temp_directory_path() / ("pm-components-contract-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    // the store: two saves -> the file holds the second, .bak the first, no .new left; Load reads back what was saved
    const State one = { { "xess", { Status::Installed, By::Auto, "applies here" } } }, two = { { "xess", { Status::Removed, By::User, "the user's uncheck" } } };
    CHECK(Save(root, one) && Save(root, two));
    bool ok = false; const State back = Load(root, &ok);
    CHECK(ok && ReadFile(root / kStateFile) == StateText(two) && ReadFile(fs::path(root / kStateFile).concat(".bak")) == StateText(one) && !fs::exists(fs::path(root / kStateFile).concat(".new")));
    CHECK(back.size() == 1 && back.at("xess").status == Status::Removed && back.at("xess").by == By::User && back.at("xess").why == "the user's uncheck");

    // a damaged file: Load falls back to .bak's user records, and the next Save keeps that .bak (a damaged file never replaces it)
    const auto damage = [&] { std::ofstream(root / kStateFile, std::ios::binary | std::ios::trunc) << "{\"version\": 1, \"rec"; };
    CHECK(Save(root, two));   // .bak = two (the user's removal)
    damage(); ok = true; const State fell = Load(root, &ok);
    CHECK_EQ(!ok && fell.count("xess") && fell.at("xess").status == Status::Removed ? std::string() : std::string("damaged file keeps removed"), std::string());
    damage(); CHECK(Save(root, {}));
    CHECK_EQ(ReadFile(fs::path(root / kStateFile).concat(".bak")) == StateText(two) ? std::string() : std::string("save after damage keeps .bak"), std::string());
    fs::remove(root / kStateFile); ok = false; const State lost = Load(root, &ok);
    CHECK_EQ(ok && lost.count("xess") && lost.at("xess").status == Status::Removed ? std::string() : std::string("lost file keeps removed"), std::string());
    const fs::path first = root / "first";   // one save only, then the file is lost: its .bak still holds the user's removal
    CHECK(Save(first, two)); fs::remove(first / kStateFile);
    CHECK_EQ(Load(first).count("xess") ? std::string() : std::string("first save keeps a backup"), std::string());

    // the plan, its state read back from the store on the temp root: label, adapter, package, unlock off, the user's choices | wanted rows
    struct Case { const char* label; const wchar_t* gpu; const char* package; const char* off; const char* user; const char* want; };
    const Case cases[] = {
        { "not removed: A770 wants XeSS and HelixSR FG", L"8086:56A0:Intel(R) Arc(TM) A770 Graphics", "AMD", "", "", "runtime core filter xess helixsr-fg fsr-sdk" },
        { "removed by user: A770, xess removed -> no xess", L"8086:56A0:Intel(R) Arc(TM) A770 Graphics", "AMD", "", "xess=removed", "runtime core filter helixsr-fg fsr-sdk" },
        { "added by user: RTX 4090 wants xess", L"10DE:2684:NVIDIA GeForce RTX 4090", "NVIDIA", "", "xess=wanted", "runtime core filter xess" },
        { "off in any case: A770, HELIXFG (PUSHMPC_DISABLE_HELIXFG) -> no HelixSR FG", L"8086:56A0:Intel(R) Arc(TM) A770 Graphics", "AMD", "HELIXFG", "", "runtime core filter xess fsr-sdk" },
    };
    for (const Case& k : cases) {
        State s; CHECK(UserChoices(k.user, s));
        CHECK(Save(root, s));
        const std::string got = Ids(PlanProvision(Adapter(k.gpu, k.package, k.off), Load(root)).want);
        CHECK_EQ(got == k.want ? std::string() : std::string(k.label) + " got " + got, std::string());
    }

    // the operations (operations.h) on the temp root, files from a file:// fixture; Hash = the file's text (the fixture's "sha256")
    struct DiskFs : pm::update::Fs {
        bool Move(const fs::path& a, const fs::path& b) override { std::error_code e; fs::rename(a, b, e); return !e; }
        bool Exists(const fs::path& p) override { return fs::exists(p); }
        void Remove(const fs::path& p) override { std::error_code e; fs::remove_all(p, e); }
        bool RemoveFile(const fs::path& p) override { std::error_code e; return !fs::is_directory(p) && (fs::remove(p, e), !e); }
        std::string Hash(const fs::path& p) override { return fs::exists(p) ? ReadFile(p) : std::string(); }
    } disk;
    struct FileUrl : Fetch {
        bool Get(const Pinned& p, const fs::path& to) override {
            std::error_code e; fs::create_directories(to.parent_path(), e);
            return p.url.rfind("file:///", 0) == 0 && fs::copy_file(fs::path(p.url.substr(8)), to, fs::copy_options::overwrite_existing, e);
        }
    } net;
    const fs::path inst = root / "install", fix = root / "fixture";
    fs::create_directories(fix);
    std::vector<std::string> rels = { "../outside.dll" };
    const auto pin = [&](const std::string& rel) { const std::string body = "pinned " + rel; std::ofstream(fix / fs::path(rel).filename(), std::ios::binary) << body; return Pinned{ rel, "file:///" + (fix / fs::path(rel).filename()).generic_string(), body, body.size() }; };
    const Files files = [&](const Item& it, std::vector<Pinned>& ps) { if (std::string_view(it.id) != "xess") return false; for (const auto& r : rels) ps.push_back(pin(r)); return true; };
    const auto run = [&](Op o, const char* id, By by = By::User) { return Execute(inst, { o, id, by }, files, disk, net, [](const char*, const std::string&, const std::string&) {}); };
    const auto rec = [&](const char* id) { const State s = Load(inst); const auto f = s.find(id); return f == s.end() ? std::string("none") : std::string(kStatus[int(f->second.status)]) + "/" + kBy[int(f->second.by)]; };
    CHECK(!run(Op::Install, "xess").ok && !fs::exists(root / "outside.dll"));   // a rel outside the install folder is refused
    rels = { "runtime/xess/a.dll", "runtime/xess/b.dll" };
    CHECK(run(Op::Install, "xess").fetched.size() == 2);
    std::ofstream(inst / "runtime/xess/b.dll", std::ios::binary | std::ios::trunc) << "corrupted";
    const Result rep = run(Op::Repair, "xess");
    CHECK_EQ(rep.ok && rep.fetched == std::vector<std::string>{ "runtime/xess/b.dll" } && ReadFile(inst / "runtime/xess/b.dll") == "pinned runtime/xess/b.dll" ? std::string() : std::string("repair re-fetches only the corrupted file"), std::string());
    const Result core = run(Op::Uninstall, "runtime");   // a core row: refused, its installed dependants listed
    CHECK_EQ(!core.ok && core.why == "required: repair only" && core.dependants == std::vector<std::string>{ "xess" } && rec("runtime") == "none" ? std::string() : "core row refuses uninstall: got " + core.why, std::string());
    // the way back from a removal: uninstall then an explicit install of XeSS on an Intel stand-in (its plan skips, then wants it)
    const Facts a770 = Adapter(L"8086:56A0:Intel(R) Arc(TM) A770 Graphics", "AMD", "");
    const bool un = run(Op::Uninstall, "xess").ok && !fs::exists(inst / "runtime/xess/a.dll") && Ids(PlanProvision(a770, Load(inst)).want).find("xess") == std::string::npos;
    const std::string removed = rec("xess");
    const bool in = run(Op::Install, "xess").ok && Ids(PlanProvision(a770, Load(inst)).want).find("xess") != std::string::npos;
    CHECK_EQ(un && in && removed + " -> " + rec("xess") == "removed/user -> installed/user" ? std::string() : "uninstall then install flips removed -> installed: got " + removed + " -> " + rec("xess"), std::string());
    // an Auto install over the user's `wanted` keeps by:user (the RTX 4090 plan still wants it)
    State w; CHECK(UserChoices("xess=wanted", w) && Save(inst, w));
    const bool autoIn = run(Op::Install, "xess", By::Auto).ok && Ids(PlanProvision(Adapter(L"10DE:2684:NVIDIA GeForce RTX 4090", "NVIDIA", ""), Load(inst)).want).find("xess") != std::string::npos;
    CHECK_EQ(autoIn && rec("xess") == "installed/user" ? std::string() : "an Auto install keeps a user's wanted: got " + rec("xess"), std::string());
    // Reinstall (over the user's removal) and Fresh: every file removed, then fetched
    CHECK(run(Op::Uninstall, "xess").ok);
    const Result re = run(Op::Reinstall, "xess"), fr = run(Op::Fresh, "xess");
    CHECK_EQ(re.removed.size() == 2 && re.fetched.size() == 2 && fr.removed.size() == 2 && fr.fetched.size() == 2 && rec("xess") == "installed/user" ? std::string() : "reinstall and fresh remove then fetch: got " + rec("xess"), std::string());
    // a pin can only name a file: a "." pin is refused, a folder pin removes nothing and the record stays installed
    rels = { "." };
    const Result dot = run(Op::Uninstall, "xess");
    CHECK_EQ(!dot.ok && dot.why.rfind("a pinned file outside", 0) == 0 && fs::exists(inst / "runtime/xess/a.dll") ? std::string() : "a dot pin is refused: got " + dot.why, std::string());
    rels = { "runtime/xess" };
    const Result dir = run(Op::Uninstall, "xess");
    CHECK_EQ(!dir.ok && fs::exists(inst / "runtime/xess/a.dll") && rec("xess") == "installed/user" ? std::string() : "a folder pin is not removed: got " + rec("xess"), std::string());
    // Repair never installs a row with no record; an Auto uninstall of a row the user wants is refused
    rels = { "runtime/xess/a.dll", "runtime/xess/b.dll" };
    CHECK(Save(inst, {}));
    const Result norec = run(Op::Repair, "xess");
    CHECK_EQ(!norec.ok && rec("xess") == "none" ? std::string() : "repair without a record: got " + rec("xess"), std::string());
    CHECK(Save(inst, w));
    const Result autoUn = run(Op::Uninstall, "xess", By::Auto);
    CHECK_EQ(!autoUn.ok && rec("xess") == "wanted/user" && fs::exists(inst / "runtime/xess/a.dll") ? std::string() : "auto uninstall of a user's row: got " + rec("xess"), std::string());
    std::error_code ec; fs::remove_all(root, ec);

    // the plan Setup reads: a GTX 1660 (TU116) on the NVIDIA package wants the DLSS-G port under its chip's unlock; a malformed --gpu is refused
    const Facts gtx = Adapter(L"10DE:2184:NVIDIA GeForce GTX 1660", "NVIDIA", "");
    const std::string js = PlanJson(gtx, PlanProvision(gtx, {}));
    CHECK(js.find("{\"id\": \"dlssg-port\", \"install\": true, \"source\": \"pin:dlssg-port-pin.json#zip\", \"unlock\": \"TuringDlssg\", \"community\": true, \"why\": \"applies here\"}") != std::string::npos);
    pm::JValue v; std::string err;
    CHECK(pm::JsonParse(js, v, err) && v.get("want") && v.get("skipped") && v.get("want")->a.size() + v.get("skipped")->a.size() == std::size(kCatalogue));
    State u;
    CHECK(!UserChoices("nope=removed", u) && !UserChoices("xess=installed", u) && !UserChoices("xess", u));
    Facts bad;
    CHECK(!AdapterFacts(L"10DE", bad) && !AdapterFacts(L"10DE:zz:x", bad) && AdapterFacts(L"10DE:2184:a:b", bad) && bad.name == L"a:b");
}
