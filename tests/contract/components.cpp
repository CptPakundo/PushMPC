// Module "components": contract of the component manager's engine (logic/components/components.h) on a temp root: the install-state
// store's one writer (.new -> file, previous kept as .bak), the provisioning plan read back through it, and the plan as Setup reads
// it (PlanJson, the updater's --components plan --json; AdapterFacts its --gpu), and the operations' executor (operations.h) with a
// file:// fixture. No registry, no LOCALAPPDATA, no install folder, no network.
#include "../../base/sha256.h"
#include "logic_test.h"
#include "../../logic/components/commands.h"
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
        { "not removed: A770 wants XeSS and HelixSR FG", L"8086:56A0:Intel(R) Arc(TM) A770 Graphics", "AMD", "", "", "runtime core filter xess helixsr-common helixsr-fg fsr-sdk onnxruntime pmml-openvino artcnn cunny animesr content-model" },
        { "removed by user: A770, xess removed -> no xess", L"8086:56A0:Intel(R) Arc(TM) A770 Graphics", "AMD", "", "xess=removed", "runtime core filter helixsr-common helixsr-fg fsr-sdk onnxruntime pmml-openvino artcnn cunny animesr content-model" },
        { "added by user: RTX 4090 wants xess", L"10DE:2684:NVIDIA GeForce RTX 4090", "NVIDIA", "", "xess=wanted", "runtime core filter xess onnxruntime pmml-trt-rtx artcnn cunny animesr content-model" },
        { "off in any case: A770, HELIXFG (PUSHMPC_DISABLE_HELIXFG) -> no HelixSR FG", L"8086:56A0:Intel(R) Arc(TM) A770 Graphics", "AMD", "HELIXFG", "", "runtime core filter xess fsr-sdk onnxruntime pmml-openvino artcnn cunny animesr content-model" },
        { "a removed EP: the anime upscalers get the DirectML build", L"10DE:2684:NVIDIA GeForce RTX 4090", "NVIDIA", "", "pmml-trt-rtx=removed", "runtime core filter directml onnxruntime-directml artcnn cunny animesr content-model" },
        { "EP and anime upscalers removed: no ONNX Runtime either", L"10DE:2684:NVIDIA GeForce RTX 4090", "NVIDIA", "", "pmml-trt-rtx=removed,artcnn=removed,cunny=removed,animesr=removed", "runtime core filter content-model" },
        { "auto after removed: Auto decides again", L"10DE:2684:NVIDIA GeForce RTX 4090", "NVIDIA", "", "pmml-trt-rtx=removed,pmml-trt-rtx=auto", "runtime core filter onnxruntime pmml-trt-rtx artcnn cunny animesr content-model" },
        { "an adapter fact without a PCI vendor id", L"0000:0000:Qualcomm(R) Adreno(TM) 8cx Gen 3", "NVIDIA", "", "", "runtime core filter onnxruntime pmml-qnn artcnn cunny animesr content-model" },
    };
    for (const Case& k : cases) {
        State s; CHECK(UserChoices(k.user, s));
        CHECK(Save(root, s));
        const Plan pl = PlanProvision(Adapter(k.gpu, k.package, k.off), Load(root));
        const std::string got = Ids(pl.want);
        CHECK_EQ(got == k.want ? std::string() : std::string(k.label) + " got " + got, std::string());
        for (const Action& a : pl.want)   // a wanted row's requires are wanted (the pull, transitive)
            for (std::string_view q : pm::ListArg(kCatalogue[a.row].needs, '|'))
                CHECK_EQ([&] { for (std::string_view x : pm::ListArg(q, '/')) if ((" " + got + " ").find(" " + std::string(x) + " ") != std::string::npos) return true; return false; }() ? std::string() : std::string(k.label) + ": " + kCatalogue[a.row].id + " wanted without " + std::string(q), std::string());
    }
    const auto offer = [](const char* arch) { Facts f = Adapter(L"10DE:2684:NVIDIA GeForce RTX 4090", "NVIDIA", ""); f.arch = arch; std::string w; for (const Action& a : PlanProvision(f, {}).skipped) if (std::string_view(kCatalogue[a.row].id) == "nvidia-vfx-arm64") w = a.why; return w; };
    CHECK_EQ("a processor's row: " + offer("arm64") + " / " + offer("x64"), std::string("a processor's row: offered / not for this processor (x64)"));
    // ruling CM13-1 on a fixture span: "own" applies on its own AND "need" requires it; "dep" is a dependency row. Own stays wanted on
    // its own (no requiredBy: Setup's Get-WantedParts keeps it); the user's removal of own wins over the pull and takes need (and so
    // dep's pull) with it
    const Item pf[] = { { "base", Type::Core, Provision::Required, "", "", "", "", "release", false, "base", "", "Base" },
                        { "own", Type::Engine, Provision::Auto, "base", "", "", "", "pin:x", false, "base/own", "", "Own" },
                        { "dep", Type::Engine, Provision::Dependency, "base", "", "", "", "pin:x", false, "base/dep", "", "Dep" },
                        { "need", Type::Engine, Provision::Auto, "base|own|dep", "", "", "", "pin:x", false, "base/need", "", "Need" } };
    const auto plan = [&](const char* user) { State s; if (*user) s[user] = { Status::Removed, By::User, "" }; std::string t;
        for (const Action& a : PlanProvision({}, s, pf).want) t += (t.empty() ? "" : " ") + std::string(pf[a.row].id) + (a.requiredBy.empty() ? "" : "<" + a.requiredBy);
        return t; };
    CHECK_EQ(plan("") == "base own dep<need need" ? std::string() : "own-wanted row keeps requiredBy: got " + plan(""), std::string());
    CHECK_EQ(plan("own") == "base" ? std::string() : "user removal beats the pull: got " + plan("own"), std::string());
    std::string whyNeed; for (const Action& a : PlanProvision({}, { { "own", { Status::Removed, By::User, "" } } }, pf).skipped) if (a.row == 3) whyNeed = a.why;
    CHECK_EQ(whyNeed == "needs Own, which the user removed" ? std::string() : "plain-words why for a blocked row: got " + whyNeed, std::string());
    // AUDIT-27 F6: a skipped row installed by Auto is uninstalled by Auto (need, and dep it no longer pulls); one the user installed stays
    const auto drop = [&](By depBy) { std::string t;
        for (const Action& a : PlanProvision({}, { { "own", { Status::Removed, By::User, "" } }, { "need", { Status::Installed, By::Auto, "" } }, { "dep", { Status::Installed, depBy, "" } } }, pf).skipped)
            if (a.act) t += (t.empty() ? "" : " ") + std::string(pf[a.row].id);
        return t; };
    CHECK_EQ(drop(By::Auto) == "dep need" && drop(By::User) == "need" ? std::string() : "skipped + installed by Auto -> uninstall: got " + drop(By::Auto) + " / " + drop(By::User), std::string());

    // the operations (operations.h) on the temp root, files from a file:// fixture; Hash = the file's text (the fixture's "sha256")
    struct TestFs : DiskFs {
        std::string Hash(const fs::path& p) override { return fs::exists(p) ? ReadFile(p) : std::string(); }
        fs::path held;   // a stand-in player's module: it holds every folder the module lies in or below
        std::string Holders(const fs::path& d) override { return !held.empty() && (held.generic_string() + "/").rfind(d.generic_string() + "/", 0) == 0 ? "player (pid 7)" : ""; }
    } disk;
    struct FileUrl : Fetch {
        bool Get(const Pinned& p, const fs::path& to) override {
            std::error_code e; fs::create_directories(to.parent_path(), e);
            gets++; return p.url.rfind("file:///", 0) == 0 && fs::copy_file(fs::path(p.url.substr(8)), to, fs::copy_options::overwrite_existing, e);
        }
        int gets = 0; std::string members, signer = "Vendor";   // an "archive" holds, for each member, its own name
        bool lacks = false;
        bool Unpack(const fs::path& arc, const std::vector<std::string>& m, const fs::path& to) override {   // "*x": the archive keeps x below a folder of its own name
            std::error_code e;
            for (const auto& x : m) { members += x + " "; const fs::path at = to / (x[0] == '*' ? "Package 1/" + x.substr(1) : x); fs::create_directories(at.parent_path(), e); std::ofstream(at, std::ios::binary) << "pinned:" << x; }
            return fs::exists(arc) && !lacks;
        }
        bool Signed(const fs::path&, const std::string& name) override { return name == signer; }
    } net;
    {   // SHA-256, FIPS 180-4 test vectors (base/sha256.h)
    pm::Sha256 a; CHECK_EQ(a.HexUpper(), std::string("E3B0C44298FC1C149AFBF4C8996FB92427AE41E4649B934CA495991B7852B855"));
    pm::Sha256 b; b.Update("abc", 3); CHECK_EQ(b.HexUpper(), std::string("BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD"));
    pm::Sha256 c; const char* m = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"; c.Update(m, std::strlen(m));
    CHECK_EQ(c.HexUpper(), std::string("248D6A61D20638B8E5C026930C3E6039A33CE45964FF2167F6ECEDD419DB06C1"));
    pm::Sha256 d; std::string mil(1000000, 'a'); d.Update(mil.data(), 1000); d.Update(mil.data() + 1000, mil.size() - 1000);
    CHECK_EQ(d.HexUpper(), std::string("CDC76E5C9914FB9281A1C7E284D73E67F1809A48A497200E046D39CCC7112CD0"));
    }
    const fs::path inst = root / "install", fix = root / "fixture";
    fs::create_directories(fix);
    // a fixture catalogue span: one release row and one pin row whose folder lies outside every release folder (the real engine rows all
    // lie inside runtime's and meet the gap rule, last row); the pin data in the generated shape, written from rels
    const Item fx[] = { { "runtime", Type::Core, Provision::Required, "", "", "", "", "release", false, "runtime", "", "Runtime" },
                        { "xess", Type::Engine, Provision::Auto, "runtime", "", "", "", "pin:fixture", false, "addons/xess", "", "XeSS" } };
    std::vector<std::string> rels = { "addons/xess/../../outside.dll" };
    const auto pin = [&](const std::string& rel) { const std::string body = "pinned " + rel; std::ofstream(fix / fs::path(rel).filename(), std::ios::binary) << body; return Pinned{ rel, "file:///" + (fix / fs::path(rel).filename()).generic_string(), body, body.size() }; };
    const auto data = [&](const char* id, bool url) { std::string t = std::string("{\"") + id + "\": {\"files\": [";   // !url: archive members
        for (const auto& r : rels) { const Pinned p = pin(r); t += (t.back() == '[' ? "" : ", ") + std::string("{\"rel\": \"") + p.rel + (url ? "\", \"url\": \"" + p.url : std::string("\", \"from\": \"a.dll")) + "\", \"sha256\": \"" + p.sha256 + "\", \"size\": " + std::to_string(p.size) + "}"; }
        return t + "]}}"; };
    const auto run = [&](Op o, const char* id, By by = By::User, bool url = true) { return Execute(inst, { o, id, by }, fx, data("xess", url), disk, net, [](const char*, const std::string&, const std::string&) {}); };
    const auto rec = [&](const char* id) { const State s = Load(inst); const auto f = s.find(id); return f == s.end() ? std::string("none") : std::string(kStatus[int(f->second.status)]) + "/" + kBy[int(f->second.by)]; };
    const Result dd = run(Op::Install, "xess");
    CHECK_EQ(!dd.ok && dd.why.rfind("a pinned file outside", 0) == 0 && !fs::exists(inst / "outside.dll") ? std::string() : "dotdot pin refused: got " + dd.why, std::string());
    rels = { "addons/xess2/a.dll" };
    const Result sib = run(Op::Install, "xess");
    CHECK_EQ(!sib.ok && sib.why.rfind("a pinned file outside", 0) == 0 && !fs::exists(inst / "addons/xess2") ? std::string() : "sibling folder refused: got " + sib.why, std::string());
    const Result relrow = Execute(inst, { Op::Install, "runtime", By::User }, fx, data("runtime", true), disk, net, [](const char*, const std::string&, const std::string&) {});
    CHECK_EQ(!relrow.ok && relrow.why == "release rows come through the update loop" && relrow.fetched.empty() ? std::string() : "release row refused: got " + relrow.why, std::string());
    rels = { "addons/xess/a.dll", "addons/xess/b.dll" };
    CHECK(run(Op::Install, "xess").fetched.size() == 2);
    std::ofstream(inst / "addons/xess/b.dll", std::ios::binary | std::ios::trunc) << "corrupted";
    const Result rep = run(Op::Repair, "xess");
    CHECK_EQ(rep.ok && rep.fetched == std::vector<std::string>{ "addons/xess/b.dll" } && ReadFile(inst / "addons/xess/b.dll") == "pinned addons/xess/b.dll" ? std::string() : std::string("repair re-fetches only the corrupted file"), std::string());
    const Result core = run(Op::Uninstall, "runtime");   // a core row: refused, its installed dependants listed
    CHECK_EQ(!core.ok && core.why == "required: repair only" && core.dependants == std::vector<std::string>{ "xess" } && rec("runtime") == "none" ? std::string() : "core row refuses uninstall: got " + core.why, std::string());
    // the way back from a removal: uninstall then an explicit install of XeSS on an Intel stand-in (its plan skips, then wants it)
    const Facts a770 = Adapter(L"8086:56A0:Intel(R) Arc(TM) A770 Graphics", "AMD", "");
    const bool un = run(Op::Uninstall, "xess").ok && !fs::exists(inst / "addons/xess/a.dll") && Ids(PlanProvision(a770, Load(inst)).want).find("xess") == std::string::npos;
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
    CHECK_EQ(!dot.ok && dot.why.rfind("a pinned file outside", 0) == 0 && fs::exists(inst / "addons/xess/a.dll") ? std::string() : "a dot pin is refused: got " + dot.why, std::string());
    rels = { "addons/xess/sub" }; fs::create_directories(inst / "addons/xess/sub");
    const Result dir = run(Op::Uninstall, "xess");
    CHECK_EQ(!dir.ok && fs::exists(inst / "addons/xess/a.dll") && rec("xess") == "installed/user" ? std::string() : "a folder pin is not removed: got " + rec("xess"), std::string());
    // Repair never installs a row with no record; an Auto uninstall of a row the user wants is refused
    rels = { "addons/xess/a.dll", "addons/xess/b.dll" };
    CHECK(Save(inst, {}));
    const Result norec = run(Op::Repair, "xess");
    CHECK_EQ(!norec.ok && rec("xess") == "none" ? std::string() : "repair without a record: got " + rec("xess"), std::string());
    CHECK(Save(inst, w));
    const Result autoUn = run(Op::Uninstall, "xess", By::Auto);
    CHECK_EQ(!autoUn.ok && rec("xess") == "wanted/user" && fs::exists(inst / "addons/xess/a.dll") ? std::string() : "auto uninstall of a user's row: got " + rec("xess"), std::string());
    // a member (from) of a row that pins no archive is refused
    const Result arcUn = run(Op::Uninstall, "xess"), arcIn = run(Op::Install, "xess", By::User, false);
    CHECK_EQ(arcUn.ok && arcUn.removed.size() == 2 && !fs::exists(inst / "addons/xess/a.dll") ? std::string() : "removal passes: got " + arcUn.why, std::string());
    CHECK_EQ(!arcIn.ok && arcIn.why.rfind("a pinned file outside its folder or without its sha256", 0) == 0 && arcIn.fetched.empty() ? std::string() : "a member without its archive is refused: got " + arcIn.why, std::string());
    // in use per acted row's folder: a module held in another row's folder does not block this row; one in its own folder refuses it
    disk.held = inst / "runtime" / "core.dll";
    const Result other = run(Op::Install, "xess");
    CHECK_EQ(other.ok && !other.inUse ? std::string() : "a held file in another row's folder does not block: got " + other.why, std::string());
    disk.held = inst / "addons" / "xess" / "a.dll";
    const Result own = run(Op::Reinstall, "xess");
    CHECK_EQ(!own.ok && own.inUse && own.why == "in use by player (pid 7)" && own.removed.empty() && own.fetched.empty() ? std::string() : "a held file in this row's folder refuses it in use: got " + own.why, std::string());
    disk.held.clear();
    {   // a row that stands in for a release row's own files: in, mended, anew, and out = the owner's own bytes back, from the package of the installed
        // release (its signed list: the test key's signature is the list itself), named one thing wrong at a time: then nothing changes
        const fs::path o = root / "own", at = "runtime/runtime_local/amd/fidelityfx"; const std::string dll = "runtime_local/amd/fidelityfx/amd_fidelityfx_", sha(64, 'A');
        const auto b64 = [](const std::string& t) { return pm::B64({ t.begin(), t.end() }); };
        net.rsa = [](const auto&, const auto&, const std::string& data, const auto& sig) { return std::string(sig.begin(), sig.end()) == data ? "" : pm::kNotSigned; };
        const auto put = [](const fs::path& f, const std::string& t) { fs::create_directories(f.parent_path()); std::ofstream(f, std::ios::binary) << t; };
        std::string files, restore, lines;
        for (const char* n : { "upscaler", "loader" }) {
            const std::string rel = dll + n + "_dx12.dll", was = "pinned:*" + rel; std::string win = rel; std::replace(win.begin(), win.end(), '/', '\\');
            put(fix / (n + std::string(".new")), std::string("new-") + n); put(o / "runtime" / rel, was);
            files += (files.empty() ? "" : ", ") + std::string("{\"rel\": \"runtime/") + rel + "\", \"url\": \"file:///" + (fix / (n + std::string(".new"))).generic_string() + "\", \"sha256\": \"new-" + n + "\", \"size\": 5}";
            restore += (restore.empty() ? "" : ", ") + std::string("{\"rel\": \"runtime/") + rel + "\", \"from\": \"" + rel + "\", \"sha256\": \"" + was + "\", \"size\": 9}";
            lines += "file " + was + " 9 " + win + "\r\n";
        }
        const std::string pins = "{\"fsr-sdk\": {\"files\": [" + files + "], \"restore\": [" + restore + "]}}";
        const std::string mf = "component=runtime\r\npackage-sha256=" + sha + "\r\nvendor=AMD\r\nversion=v1-amd\r\noptional=old.dll\r\nfile AA 2 a.dll\r\n" + lines + "file BB 2 z.dll\r\n";
        const auto release = [&](const char* tag, const char* version, const char* sum = nullptr) { return std::string("{\"schema\": 3, \"release\": \"1\", \"tag\": \"") + tag + "\", \"components\": [{\"name\": \"runtime\", \"vendor\": \"AMD\", \"version\": \"" + version + "\", \"url\": \"p.zip\", \"sha256\": \"" + (sum ? sum : sha) + "\"}]}"; };
        put(o / "runtime/manifest.txt", mf); put(o / "filter" / kKeyFile, "<Modulus>" + b64("m") + "</Modulus><Exponent>" + b64("e") + "</Exponent>");
        const auto web = [&](const std::string& list, const std::string& sig, const std::string& zip, bool bundle = true) { fs::remove_all(o / kTemp); put(fix / "release.json", list); put(fix / "release.json.sig", b64(sig)); put(fix / "p.zip", zip);
            put(o / "filter" / kBundleFile, bundle ? "{\"tag\": \"v1\", \"list\": \"file:///" + (fix / "release.json").generic_string() + "\"}" : ""); };
        const auto go = [&](Op op) { net.gets = 0; const Result r = Execute(o, { op, "fsr-sdk", By::User }, kCatalogue, pins, disk, net, [](const char*, const std::string&, const std::string&) {});
            const State s = Load(o); const auto f = s.find("fsr-sdk");
            return (r.ok ? "ok " : r.why + " ") + std::to_string(r.fetched.size()) + std::to_string(r.removed.size()) + " " + (f == s.end() ? "none" : kStatus[int(f->second.status)]) + " " + ReadFile(o / at / "amd_fidelityfx_loader_dx12.dll"); };
        const std::string good = release("v1", "v1-amd"), was = "pinned:*" + dll + "loader_dx12.dll";
        CHECK_EQ(go(Op::Install), std::string("ok 20 installed new-loader"));
        const std::string with = ReadFile(o / "runtime/manifest.txt");
        CHECK_EQ("the new files' lines: " + std::to_string(with.find("file new-loader 5 runtime_local\\amd") != with.npos && with.find("pinned:") == with.npos && with.find("optional=old.dll\r\n") != with.npos), std::string("the new files' lines: 1"));
        const struct { const char* label; std::string list, sig, zip; bool bundle, lacks; std::string want; } rows[] = {
            { "a copy that does not say its release", good, good, sha, false, false, "this copy does not say which release it came from; set it up again from a download" },
            { "a wrong signature", good, "another", sha, true, false, "the list of release v1 is refused: the signature does not match the release key" },
            { "a list of another release", release("v2", "v1-amd"), release("v2", "v1-amd"), sha, true, false, "the list is for release v2, this copy is v1" },
            { "a runtime of another version", release("v1", "v2-amd"), release("v1", "v2-amd"), sha, true, false, "release v1 does not list the installed runtime (v1-amd)" },
            { "another package of this version", release("v1", "v1-amd", std::string(64, 'B').c_str()), release("v1", "v1-amd", std::string(64, 'B').c_str()), sha, true, false, "release v1 does not list the installed runtime (v1-amd)" },
            { "a changed package", good, good, "changed", true, false, "could not be downloaded: its archive is not the expected one" },
            { "a package without the file", good, good, sha, true, true, "could not be downloaded: its archive could not be unpacked" },
        };
        for (const auto& k : rows) { web(k.list, k.sig, k.zip, k.bundle); net.lacks = k.lacks; const std::string got = go(Op::Uninstall); net.lacks = false;
            CHECK_EQ(std::string(k.label) + ": " + got + (ReadFile(o / "runtime/manifest.txt") == with ? "" : ", the manifest changed"), std::string(k.label) + ": fsr-sdk: " + k.want + " 00 installed new-loader"); }
        web(good, good, sha);
        put(o / at / "amd_fidelityfx_loader_dx12.dll", "broken");
        const std::string mended = go(Op::Repair);
        CHECK_EQ(mended + " / " + go(Op::Reinstall), std::string("ok 10 installed new-loader / ok 20 installed new-loader"));
        fs::remove(fix / "loader.new");
        CHECK_EQ("a reinstall that cannot fetch leaves the part: " + go(Op::Reinstall), "a reinstall that cannot fetch leaves the part: fsr-sdk: could not be downloaded 00 installed new-loader");
        CHECK_EQ("the manifest with it: " + ReadFile(o / "runtime/manifest.txt"), "the manifest with it: " + with);
        CHECK_EQ("out: " + go(Op::Uninstall), "out: ok 02 removed " + was);
        CHECK_EQ("the manifest as before: " + ReadFile(o / "runtime/manifest.txt"), "the manifest as before: " + mf);
        // Setup's run: the user's No holds and asks nothing again, since what lies there is the owner's
        pm::JValue pd; std::string pe; CHECK(pm::JsonParse(pins, pd, pe)); Facts amd; amd.package = "AMD"; amd.vendor = 0x1002;
        const auto asked = [&] { const State s = Load(o); int n = 0; for (const Request& q : pm::components::Provision(o, PlanProvision(amd, s), s, kCatalogue, pd, disk)) n += q.id == "fsr-sdk"; return std::to_string(n); };
        const std::string quiet = asked(); put(fix / "loader.new", "new-loader"); put(o / at / "amd_fidelityfx_loader_dx12.dll", "new-loader");
        CHECK_EQ("a removed one is asked for again only while its own bytes lie there: " + quiet + asked(), std::string("a removed one is asked for again only while its own bytes lie there: 01"));
        // a release row one of Setup's steps sets up: the host asks Setup for that step alone; its mark says whether the part is there (Setup leaves
        // no record), and a new one is brought from the installed release's own package before the old one goes. The rows follow on each other
        struct Steps : Verb {
            fs::path o; TestFs& disk; FileUrl& net; std::string calls; bool stays = false, nothing = false;
            Steps(const fs::path& r, TestFs& d, FileUrl& n) : o(r), disk(d), net(n) {}
            fs::path mark() const { return o / "vsplugin/manifest.txt"; }
            std::string Ready(const Item& it) override { fs::path stage; const std::string why = BringUnit(o, kCatalogue, it, o / kTemp, disk, net, stage); calls += why.empty() && fs::is_directory(stage / it.folder) ? "package " : "none "; return why; }
            int Run(const char* v, const Item& it, bool) override {
                calls += std::string(v) + ":" + it.step + " "; std::error_code e;
                if (*v == 'i' && !nothing) { fs::create_directories(mark().parent_path(), e); std::ofstream(mark()) << "version=1"; }
                if (*v == 'u' && !stays) fs::remove(mark(), e);
                return *v == 'i' ? (nothing ? kNothingHere : 0) : *v == 'u' && stays;
            }
        } steps(o, disk, net);
        const auto unit = [&](const char* tag) { std::string t = release(tag, "1"); for (size_t i; (i = t.find("runtime")) != t.npos;) t.replace(i, 7, "vsplugin"); const size_t v = t.find(", \"vendor\": \"AMD\""); return v == t.npos ? t : t.erase(v, 17); };
        const std::string ours = unit("v1"), theirs = unit("v2");
        struct StepRow { const char* label; Op op; bool there, stays, nothing, other; const char* want; };
        for (const StepRow& k : { StepRow{ "Setup's part, no record of it: out", Op::Uninstall, true, false, false, false, "ok | uninstall:mpv | removed/user 0" },
                                  StepRow{ "once more: nothing to ask", Op::Uninstall, false, false, false, false, "ok |  | removed/user 0" },
                                  StepRow{ "the way back", Op::Install, false, false, false, false, "ok | package install:mpv | installed/user 1" },
                                  StepRow{ "anew", Op::Reinstall, true, false, false, false, "ok | package ask:mpv uninstall:mpv install:mpv | installed/user 1" },
                                  StepRow{ "its package cannot be had: it stays", Op::Reinstall, true, false, false, true, "VapourSynth plugin: the list is for release v2, this copy is v1 | none | installed/user 1" },
                                  StepRow{ "Setup could not take it out", Op::Uninstall, true, true, false, false, "VapourSynth plugin could not be removed (exit 1) | uninstall:mpv | installed/user 1" },
                                  StepRow{ "no player here any more", Op::Reinstall, true, false, true, false, "VapourSynth plugin: nothing here to set it up from (its player or the unpacked download is missing) | package ask:mpv uninstall:mpv install:mpv | failed/user 0" } }) {
            const std::string& l = k.other ? theirs : ours; web(l, l, sha);
            if (k.there) { fs::create_directories(steps.mark().parent_path()); std::ofstream(steps.mark()) << "version=1"; }
            steps.calls.clear(); steps.stays = k.stays; steps.nothing = k.nothing;
            const Result r = Execute(o, { k.op, "vsplugin", By::User }, kCatalogue, "{}", disk, net, [](const char*, const std::string&, const std::string&) {}, &steps);
            const Record rec = Load(o)["vsplugin"]; if (!steps.calls.empty()) steps.calls.pop_back();
            CHECK_EQ(std::string(k.label) + ": " + (r.ok ? "ok" : r.why) + " | " + steps.calls + " | " + kStatus[int(rec.status)] + "/" + kBy[int(rec.by)] + " " + (fs::exists(steps.mark()) ? "1" : "0"), std::string(k.label) + ": " + k.want);
        }
        State gone = Load(o); gone["vsplugin"] = { Status::Installed, By::User, "" }; Save(o, gone);
        CHECK_MSG(!LoadSeen(o).count("vsplugin"), "a part of Setup's that is gone since is not listed as there");
        put(o / "vapoursynth/lib/site-packages/vapoursynth/vsscript.dll", "x");
        CHECK_MSG(LoadSeen(o).count("vapoursynth") && !LoadSeen(o).count("vapoursynth-python"), "pinned rows Setup lays down itself are there when their marks are");
        for (const bool no : { false, true }) {   // a repair in the app gave them records by Auto: a plan keeps them, and the user's No to the one takes the other along
            const State s = { { "vapoursynth", { no ? Status::Removed : Status::Installed, no ? By::User : By::Auto, "" } }, { "vapoursynth-python", { Status::Installed, By::Auto, "" } } };
            std::string out; for (const Action& a : PlanProvision(amd, s).skipped) if (a.act) out += std::string(kCatalogue[a.row].id) + " ";
            CHECK_EQ("goes: " + out, std::string(no ? "goes: vapoursynth-python " : "goes: "));
        }
        put(o / "plex/plex.json", "{}");   // Plex by its other way (the swapped libmpv), set up by Setup: the list shows it, and a plan leaves it to Setup
        const std::string lists = ListJson(o, amd, LoadSeen(o), {}); const size_t pl = lists.find("\"plexnative\"");
        CHECK(pl != lists.npos && lists.substr(pl, lists.find('}', pl) - pl).find("\"status\": \"installed\", \"by\": \"auto\"") != lists.npos);
        for (const Request& q : pm::components::Provision(o, PlanProvision(amd, LoadSeen(o)), LoadSeen(o), kCatalogue, pd, disk)) CHECK_MSG(q.id != "plexnative" && q.id != "vsplugin", "Setup's own steps are not asked for by its provision: %s", q.id.c_str());
    }
    // one archive, its members into the runtime's folder: they join its manifest (a DLL that is new there is optional= too) and leave it again
    {
        const fs::path rt = root / "arch"; const Item ax[] = { { "runtime", Type::Core, Provision::Required, "", "", "", "", "release", false, "runtime", "", "Runtime" },
                                                               { "part", Type::Engine, Provision::Auto, "runtime", "", "", "", "pin:fixture", false, "runtime/part", "", "Part" } };
        std::ofstream(fix / "a.zip", std::ios::binary) << "the archive";
        const std::string base = "version=1\r\noptional=old.dll\r\nfile AA 2 base.dll\r\n", added = "version=1\r\noptional=old.dll|part\\a.dll\r\nfile AA 2 base.dll\r\nfile pinned:in/a.dll 5 part\\a.dll\r\nfile pinned:in/b.txt 5 part\\b.txt\r\n";
        const auto pins = [&](const std::string& from, const char* sha = "the archive") { return "{\"part\": {\"url\": \"file:///" + (fix / "a.zip").generic_string() + "\", \"sha256\": \"" + sha + "\", \"signer\": \"Vendor\", \"files\": [{\"rel\": \"runtime/part/a.dll\", \"from\": \"" + from +
            "\", \"sha256\": \"pinned:" + from + "\", \"size\": 5}, {\"rel\": \"runtime/part/b.txt\", \"from\": \"in/b.txt\", \"sha256\": \"pinned:in/b.txt\", \"size\": 5}]}}"; };
        const auto go = [&](Op o, const std::string& p) { net.gets = 0; net.members.clear(); const Result r = Execute(rt, { o, "part", By::User }, ax, p, disk, net, [](const char*, const std::string&, const std::string&) {});
            return (r.ok ? "ok" : r.why + (r.file.empty() ? "" : " (" + r.file + ")")) + "/" + std::to_string(net.gets) + "/" + net.members + (fs::exists(rt / "runtime/part/a.dll") ? "/there" : "/none"); };
        const auto list = [&] { return ReadFile(rt / "runtime/manifest.txt"); };
        const auto listed = [&](const std::string& done) { return done + " " + list(); };   // the operation first, then the manifest
        CHECK_EQ(go(Op::Install, pins("in/a.dll")), std::string("part: the runtime is not installed/0//none"));
        fs::create_directories(rt / "runtime"); std::ofstream(rt / "runtime/manifest.txt", std::ios::binary) << base;
        for (const char* bad : { "../a.dll", "in/../../a.dll", "/a.dll", "C:/a.dll", "in\\\\a.dll", "-C", "@list" })   // a member's path is an unpacker's argument
            CHECK_EQ(go(Op::Install, pins(bad)).rfind("a pinned file outside its folder", 0) == 0 && list() == base ? std::string() : std::string("a member path is refused: ") + bad, std::string());
        CHECK_EQ(go(Op::Install, pins("in/a.dll", "another archive")), std::string("part: could not be downloaded: its archive is not the expected one (runtime/part/a.dll)/1//none"));
        net.signer = "Somebody";
        CHECK_EQ(go(Op::Install, pins("in/a.dll")), std::string("part: a file of it is not validly signed by Vendor (runtime/part/a.dll)/1/in/a.dll in/b.txt /none"));
        net.signer = "Vendor"; fs::remove_all(rt / kTemp);
        CHECK_EQ(list(), base);
        CHECK_EQ(listed(go(Op::Install, pins("in/a.dll"))), "ok/1/in/a.dll in/b.txt /there " + added);
        CHECK_EQ(listed(go(Op::Repair, pins("in/a.dll"))), "ok/0//there " + added);
        // a runtime being built beside the installed one takes the whole files from there; a copy follows the file it is a copy of
        net.gets = 0; std::vector<Pinned> files; pm::JValue pd; std::string pe; CHECK(pm::JsonParse(pins("in/a.dll"), pd, pe) && Resolve(ax, ax[1], pd, files).empty());
        std::vector<Pinned> copy(1); Pinned& beside = copy[0]; beside.rel = "runtime/part/c.dll"; beside.copy = "runtime/part/a.dll"; CHECK(SafePin(beside, "runtime/part"));
        const auto quiet = [](const char*, const std::string&) {}; const Place built{ rt / "built", 8 };
        CHECK_EQ(Bring(rt, rt / "tmp", built, files, disk, net, quiet), std::string());
        CHECK_EQ(std::to_string(net.gets) + ReadFile(rt / "built/part/a.dll"), std::string("0pinned:in/a.dll"));
        CHECK_EQ(Bring(rt, rt / "tmp", built, copy, disk, net, quiet), std::string());
        CHECK_EQ(ReadFile(rt / "built/part/c.dll"), std::string("pinned:in/a.dll"));
        CHECK_EQ(listed(go(Op::Uninstall, pins("in/a.dll"))), "ok/0//none " + base);
    }
    // Provision brings a PC to its plan: the engine's own rows only (runtime is a release row, gap lies in its folder, which is not there), installed
    // where missing, repaired where recorded, removed after the user's choice even though that choice replaced the installed record
    const fs::path pv = root / "provision";
    const Item px[] = { { "runtime", Type::Core, Provision::Required, "", "", "", "", "release", false, "runtime", "", "Runtime" },
                        { "gap", Type::Engine, Provision::Auto, "runtime", "", "", "", "pin:fixture", false, "runtime/gap", "", "Gap" },
                        { "xess", Type::Model, Provision::Auto, "", "", "", "", "pin:fixture", false, "addons/xess", "", "Model" } };
    rels = { "addons/xess/a.dll", "addons/xess/b.dll" };
    pm::JValue parsed; std::string perr; CHECK(pm::JsonParse(data("xess", true), parsed, perr));
    const auto provision = [&](const char* user) { std::string t; State s = Load(pv); CHECK(UserChoices(user, s) && Save(pv, s));
        for (const Request& q : pm::components::Provision(pv, PlanProvision({}, s, px), s, px, parsed, disk)) {
            const Result r = Execute(pv, q, px, data("xess", true), disk, net, [](const char*, const std::string&, const std::string&) {});
            t += (t.empty() ? "" : " ") + std::string(kOps[int(q.op)]) + ":" + q.id + (r.ok ? "" : "!" + r.why) + "/" + std::to_string(r.fetched.size() + r.removed.size()); }
        return t; };
    const std::string p1 = provision(""), p2 = provision(""), p3 = provision("xess=removed"), p4 = provision(""), p5 = provision("xess=auto");
    CHECK_EQ(p1 + " | " + p2 + " | " + p3 + " | " + p4 + " | " + p5, std::string("install:xess/2 | repair:xess/0 | uninstall:xess/2 |  | install:xess/2"));
    {   // "a/b" (any one will do), a processor's own files, a file that is text, and what a change makes out of date (resets)
        const auto row = [](const char* id, const char* needs, const char* folder, bool dep = false, const char* arch = "") { return Item{ id, Type::Engine, dep ? Provision::Dependency : Provision::Auto, needs, "", "", "", "pin:x", false, folder, "", id, "windows", arch }; };
        const Item af[] = { row("dml", "", "m/b", true), row("a", "", "m/a", true), row("b", "dml", "m/b", true), row("ep", "a", "m/ep"), row("x64", "a", "m/x64", false, "x64"), row("up", "a/b", "m/up") };
        const auto one = [&](const std::string& id, const std::string& rel, const std::string& more = "") { const Pinned p = pin(rel);
            return "\"" + id + "\": {\"resets\": \"m/bench.json\", \"files\": [{\"rel\": \"" + rel + "\", \"url\": \"" + p.url + "\", \"sha256\": \"" + p.sha256 + "\", \"size\": 1}" + more + "]}"; };
        const std::string anyPins = "{" + one("dml", "m/b/dml.dll") + ", " + one("a", "m/a/a.dll") + ", " + one("a@arm64", "m/a/arm.dll") + ", " + one("b", "m/b/b.dll") + ", " +
            one("ep", "m/ep/ep.dll", ", {\"rel\": \"m/ep/ep.json\", \"text\": \"said\", \"sha256\": \"said\", \"size\": 4}") + ", " + one("x64", "m/x64/x.dll") + ", " + one("up", "m/up/up.bin") + "}";
        pm::JValue ap; CHECK(pm::JsonParse(anyPins, ap, perr));
        const auto mute = [](const char*, const std::string&, const std::string&) {};
        const auto go = [&](const fs::path& d, const char* ep, const std::string& arch) {   // ep: "" = Auto decides, else its user's record
            State s = Load(d); if (*ep) s["ep"] = { Status::Removed, By::User, "" }; else if (s.count("ep") && s["ep"].by == By::User) s.erase("ep");
            CHECK(Save(d, s)); Facts f; f.arch = arch; std::string t;
            for (const Request& q : pm::components::Provision(d, PlanProvision(f, s, af), s, af, ap, disk, arch)) { const Result r = Execute(d, q, af, anyPins, disk, net, mute, nullptr, f); t += (t.empty() ? "" : " ") + std::string(kOps[int(q.op)]) + ":" + q.id + (r.ok ? "" : "!" + r.why); }
            return t; };
        const fs::path d = root / "any", e = root / "arm"; const auto measured = [&](const fs::path& x) { std::ofstream(x / "m/bench.json") << "ms"; };
        CHECK_EQ("any: " + go(d, "", "x64"), std::string("any: install:a install:ep install:x64 install:up"));
        CHECK_EQ("text: " + ReadFile(d / "m/ep/ep.json"), std::string("text: said"));
        measured(d); const std::string same = go(d, "", "x64"); CHECK_EQ("resets: nothing changed " + std::to_string(fs::exists(d / "m/bench.json")) + " " + same, std::string("resets: nothing changed 1 repair:a repair:ep repair:x64 repair:up"));
        const std::string arm = go(e, "", "arm64"); CHECK_EQ("arch: " + arm + (fs::exists(e / "m/a/arm.dll") && !fs::exists(e / "m/a/a.dll") ? " own files" : " the other's files"), std::string("arch: install:a install:ep install:up own files"));
        measured(e);
        CHECK_EQ("any: " + go(e, "no", "arm64"), std::string("any: uninstall:ep install:dml install:b repair:up uninstall:a"));   // what takes its place first
        CHECK_EQ("resets: a change " + std::to_string(fs::exists(e / "m/bench.json")), std::string("resets: a change 0"));
        CHECK_EQ("any: " + go(e, "", "arm64"), std::string("any: install:a install:ep repair:up uninstall:b uninstall:dml"));
        const fs::path u = root / "alone"; const Result r = Execute(u, { Op::Install, "up", By::User }, af, anyPins, disk, net, mute);   // the user's add brings what it needs
        const State got = Load(u); CHECK_EQ("any: " + std::to_string(r.fetched.size()) + (got.count("b") && got.at("b").by == By::Auto && got.count("dml") && !got.count("a") ? " b, dml by Auto" : " ?"), std::string("any: 3 b, dml by Auto"));
        // a requirement that only Windows can meet asks nothing on Linux
        const std::string sr = "{" + one("artcnn", "pmml/graphs/anime-sr/a.onnx") + ", " + one("directml", "pmml/ort/directml/d.dll") + ", " + one("onnxruntime-directml", "pmml/ort/directml/o.dll") + "}";
        for (const char* os : { "windows", "linux" }) { Facts f; f.os = os; const Result x = Execute(root / "sr" / os, { Op::Install, "artcnn", By::User }, kCatalogue, sr, disk, net, mute, nullptr, f);
            CHECK_EQ(std::string(os) + ": " + x.why + std::to_string(x.fetched.size()), std::string(os) + ": " + (*os == 'w' ? "3" : "1")); }
    }
    // the list a user sees (ListJson): per row its state, the operations allowed now (the main one first), the version there > the newer one, the download,
    // who keeps it (k), goes with it (g) and comes back with it (c); one operation's outcome is the next row's start
    {
        const fs::path l = root / "list"; const auto mute = [](const char*, const std::string&, const std::string&) {};
        const Item lc[] = { { "base", Type::Core, Provision::Required, "", "", "", "", "release", false, "base", "", "Base" }, { "dep", Type::Engine, Provision::Dependency, "", "", "", "", "pin:x", false, "x/dep", "", "Dep" },
                            { "part", Type::Engine, Provision::Auto, "dep", "", "", "", "pin:x", false, "x/part", "", "Part" }, { "top", Type::Engine, Provision::Offer, "part", "", "", "", "pin:x", false, "x/top", "", "Top" },
                            { "nv", Type::Engine, Provision::Auto, "", "", "NVIDIA", "", "pin:x", false, "x/nv", "", "Nv" }, { "sw", Type::Engine, Provision::Auto, "", "", "", "HelixFg", "pin:x", false, "x/sw", "", "Sw" },
                            { "win", Type::Engine, Provision::Auto, "", "", "", "", "pin:x", false, "x/win", "", "Win" } };
        const auto pins = [&](const char* v) { std::string t = "{"; for (const char* id : { "dep", "part", "top", "nv", "sw" }) t += std::string(t.size() > 1 ? ", " : "") + "\"" + id + "\": {\"version\": \"" + v + "\", \"files\": [{\"rel\": \"x/" + id + "/a\", \"text\": \"" + v + "\", \"sha256\": \"" + v + "\", \"size\": 7}]}"; return t + "}"; };
        struct ListRow { const char *label, *op, *id, *pins; bool along; const char* want; };
        for (const ListRow& k : { ListRow{ "fresh", "", "", "1", false, "base:outside:: dep:absent:install:1 part:absent:install:1 top:absent:install:1 nv:unfit::1 sw:off::1 win:outside::" },
                                  ListRow{ "a part and what it needs", "install", "part", "1", false, "base:outside:: dep:installed:repair,reinstall:1 k=Part g=Part part:installed:repair,reinstall,uninstall:1 top:absent:install:1 nv:unfit::1 sw:off::1 win:outside::" },
                                  ListRow{ "one on top of it", "install", "top", "1", false, "base:outside:: dep:installed:repair,reinstall:1 k=Part,Top g=Top,Part part:installed:repair,reinstall,uninstall:1 g=Top top:installed:repair,reinstall,uninstall:1 nv:unfit::1 sw:off::1 win:outside::" },
                                  ListRow{ "newer files", "", "", "2", false, "base:outside:: dep:update:repair,reinstall:1>2 k=Part,Top g=Top,Part part:update:repair,reinstall,uninstall:1>2 g=Top top:update:repair,reinstall,uninstall:1>2 nv:unfit::2 sw:off::2 win:outside::" },
                                  ListRow{ "one brought up to date", "repair", "part", "2", false, "base:outside:: dep:update:repair,reinstall:1>2 k=Part,Top g=Top,Part part:installed:repair,reinstall,uninstall:2 g=Top top:update:repair,reinstall,uninstall:1>2 nv:unfit::2 sw:off::2 win:outside::" },
                                  ListRow{ "others need it: not without them", "uninstall", "part", "2", false, "=" },
                                  ListRow{ "out with what needs it", "uninstall", "part", "2", true, "base:outside:: dep:update:repair,reinstall,uninstall:1>2 part:removed:install:2 top:removed:install:2 c=Part nv:unfit::2 sw:off::2 win:outside::" },
                                  ListRow{ "the way back", "install", "top", "2", false, "base:outside:: dep:update:repair,reinstall:1>2 k=Part,Top g=Top,Part part:installed:repair,reinstall,uninstall:2 g=Top top:installed:repair,reinstall,uninstall:2 nv:unfit::2 sw:off::2 win:outside::" } }) {
            static std::string last; const std::string ps = pins(k.pins); std::string err, got; pm::JValue pj, v; CHECK(pm::JsonParse(ps, pj, err));
            if (*k.op) { const size_t o = std::find(std::begin(kOps), std::end(kOps), std::string(k.op)) - std::begin(kOps); const Result r = Execute(l, { Op(o), k.id, By::User, k.along }, lc, ps, disk, net, mute); CHECK_MSG(r.ok == (*k.want != '='), "list, %s: %s", k.label, r.why.c_str()); }
            Facts f; f.unlocksOff = { "HelixFg" }; CHECK(pm::JsonParse(ListJson(l, f, Load(l), pj, lc), v, err));
            const auto join = [](const pm::JValue* a) { std::string t; for (const pm::JValue& x : a->a) t += (t.empty() ? "" : ",") + x.s; return t; };
            for (const pm::JValue& r : v.get("rows")->a) {
                got += (got.empty() ? "" : " ") + r.str("id") + ":" + r.str("state") + ":" + join(r.get("ops")) + ":" + r.str("version") + (r.str("newer").empty() ? "" : ">" + r.str("newer"));
                for (const auto& [key, tag] : { std::pair{ "neededBy", " k=" }, { "goes", " g=" }, { "comes", " c=" } }) if (const std::string n = join(r.get(key)); !n.empty()) got += tag + n;
                if (pj.get(r.str("id").c_str()) && (r.get("files")->n != 1 || r.get("size")->n != 7)) got += " size?";
            }
            CHECK_EQ(std::string(k.label) + ": " + got, std::string(k.label) + ": " + (*k.want == '=' ? last : k.want)); last = got;
        }
        State old = Load(l); old["top"].version = ""; pm::JValue pj; std::string err; CHECK(pm::JsonParse(pins("3"), pj, err));   // a record that does not say its version: no update is claimed
        const std::string t = ListJson(l, {}, old, pj, lc); const size_t at = t.find("\"id\": \"top\"");
        CHECK_MSG(t.find("\"state\": \"installed\"", at) != t.npos && t.find("\"state\": \"update\"") < at, "list: an update is claimed without a recorded version");
        std::string cm = pins("4"); for (size_t i = 0; (i = cm.find("\"files\"", i)) != cm.npos; i += 24) cm.insert(i, "\"commit\": true, "); CHECK(pm::JsonParse(cm, pj, err));
        const std::string c = ListJson(l, {}, Load(l), pj, lc), part = c.substr(c.find("\"id\": \"part\""), 420);
        CHECK_MSG(part.find("\"state\": \"update\"") != part.npos && part.find("\"version\": \"\", \"newer\": \"\"") != part.npos, "a commit is no version: %s", part.c_str());
    }
    // a dependency row is not removed while rows installed or wanted on this PC require it: refused by name, only those rows listed
    const auto depUn = [&](const State& st) { const fs::path d = root / "dep"; fs::create_directories(d); CHECK(Save(d, st));
        return Execute(d, { Op::Uninstall, "helixsr-common", By::User }, kCatalogue, "{}", disk, net, [](const char*, const std::string&, const std::string&) {}).why; };
    const std::string dep1 = depUn({ { "helixsr-fg", { Status::Installed, By::Auto, "" } } });
    const std::string dep2 = depUn({ { "helixsr-fg", { Status::Installed, By::Auto, "" } }, { "helixsr-fsr4lite", { Status::Wanted, By::User, "" } } });
    CHECK_EQ(dep1 == "Still needed by: HelixSR frame generation" ? std::string() : "dependency refusal, one row on this PC: got " + dep1, std::string());
    CHECK_EQ(dep2 == "Still needed by: HelixSR frame generation, HelixSR FSR 4 Lite" ? std::string() : "dependency refusal, rows on this PC only: got " + dep2, std::string());
    // script rows (Linux, macOS) through the hosts' one command body: a fake script that knows install and uninstall (else 64) and exits
    // as told; every row in turn: label, command, the user's choices, the script's exit for vlc, the calls it got for vlc, vlc's record
    struct Script : Verb {
        int code = 0; bool agrees = false; std::string calls, lacks;
        std::string Ready(const Item&) override { return lacks; }
        int Run(const char* v, const Item& it, bool agreed) override {
            if (std::string_view(it.id) != "vlc") return kNothingHere;
            calls += (calls.empty() ? "" : " ") + std::string(v) + (agreed ? "+" : "");
            if (std::string_view(v) == "ask") return agrees ? 0 : code;
            return std::string_view(v) != "install" && std::string_view(v) != "uninstall" ? 64 : code == kNothingHere && *v == 'u' ? 0 : code;   // "nothing for it here" is install's answer
        }
    } script;
    const fs::path lin = root / "linux";
    const auto command = [&](const char* c, const char* user, const char* op = "") { Args a; a.command = std::string(c).substr(0, std::string_view(c).find(' ')); a.dryRun = a.command != c; a.user = user; a.op = op; a.id = "vlc"; a.ids = a.command == "adopt" ? "vlc" : ""; a.os = "linux"; a.root = lin;
        return Command(a, { disk, net, &script, [](const fs::path&) { return std::make_shared<int>(0); }, [](const fs::path&, std::string&) { return true; }, [](const std::string&) {} }); };
    struct Step { const char* label; const char* command; const char* user; const char* op; int code; int rc; const char* calls; const char* record; };
    const Step steps[] = {
        { "nothing for it here: no record", "provision", "", "", 3, 0, "install", "none" },
        { "script row runs its verb", "provision", "", "", 0, 0, "install", "installed/auto" },
        { "an installed part with nothing here now stays as it is", "provision", "", "", 3, 0, "install", "installed/auto" },
        { "a part that failed: the run says so", "provision", "", "", 1, 1, "install", "failed/auto" },
        { "the next run sets it up", "provision", "", "", 0, 0, "install", "installed/auto" },
        { "a script that cannot remove ends the run, its record stays", "provision", "vlc=removed", "", 1, 1, "uninstall", "installed/auto" },
        { "a dry run writes and runs nothing", "provision --dry-run", "vlc=removed", "", 0, 0, "", "installed/auto" },
        { "wanted on an installed part makes it the user's", "provision", "vlc=wanted", "", 0, 0, "install", "installed/user" },
        { "a user's No takes it out", "provision", "vlc=removed", "", 0, 0, "uninstall", "removed/user" },
        { "removed part stays removed", "provision", "", "", 0, 0, "", "removed/user" },
        { "a No without our record runs nothing", "run", "", "uninstall", 0, 0, "", "removed/user" },
        { "the user's install wins over the removal", "run", "", "install", 0, 0, "install", "installed/user" },
        { "reinstall: out, then in", "run", "", "reinstall", 0, 0, "ask uninstall install+", "installed/user" },
        { "a script that cannot remove keeps the record", "run", "", "uninstall", 1, 1, "uninstall", "installed/user" },
        { "repair without its files fails", "run", "", "repair", 3, 1, "install", "installed/user" },
        { "reinstall with its question open takes nothing out", "run", "", "reinstall", 3, 1, "ask", "installed/user" },
        { "... nor does a No at it", "run", "", "fresh", 4, 1, "ask", "installed/user" },
        { "repair runs install again; a failure is recorded", "run", "", "repair", 1, 1, "install", "failed/user" },
        { "declined at its question = a user's No", "provision", "", "", 4, 0, "install", "removed/user" },
        { "adopt never beats a record", "adopt", "", "", 0, 0, "", "removed/user" },
    };
    for (const Step& k : steps) {
        script.code = k.code; script.calls.clear();
        const int rc = command(k.command, k.user, k.op);
        const State s = Load(lin); const auto v = s.find("vlc");
        const std::string got = v == s.end() ? "none" : std::string(kStatus[int(v->second.status)]) + "/" + kBy[int(v->second.by)];
        CHECK_EQ(rc == k.rc && script.calls == k.calls && got == k.record ? std::string() : std::string(k.label) + ": got " + std::to_string(rc) + " '" + script.calls + "' " + got, std::string());
    }
    script.agrees = true; script.code = kNothingHere; script.calls.clear();   // agreed, and then its files are gone: failed, so the next run sets it up
    CHECK(Save(lin, { { "vlc", { Status::Installed, By::User, "" } } }));
    const int gone = command("run", "", "reinstall");
    CHECK_EQ(std::to_string(gone) + " " + script.calls + " " + kStatus[int(Load(lin)["vlc"].status)], std::string("1 ask uninstall install+ failed"));
    // the scripts' files cannot be fetched: nothing is taken out and the record stays; a removal needs none
    script.code = 0; script.lacks = "no network";
    for (const char* op : { "install", "repair", "reinstall", "fresh", "uninstall" }) {
        CHECK(Save(lin, { { "vlc", { Status::Installed, By::Auto, "" } } })); script.calls.clear();
        const int rc = command("run", "", op); const bool un = *op == 'u';
        const Status st = Load(lin)["vlc"].status;
        CHECK_EQ((un ? rc == 0 && script.calls == "uninstall" : rc == 1 && script.calls.empty() && st == Status::Installed) ? std::string() : std::string("a source that cannot be fetched: nothing is taken out, ") + op + ": got " + std::to_string(rc) + " " + script.calls + " " + kStatus[int(st)], std::string());
    }
    script.lacks.clear();
    // a damaged file keeps script rows (who set the part up is on no disk); remove-all then takes them out and leaves no store behind
    script.code = 0;
    CHECK(Save(lin, { { "vlc", { Status::Installed, By::Auto, "" } }, { "xess", { Status::Installed, By::Auto, "" } } }) && Save(lin, Load(lin)));
    std::ofstream(lin / kStateFile, std::ios::binary | std::ios::trunc) << "{\"rec";
    const State hurt = Load(lin);
    CHECK_EQ(hurt.count("vlc") && !hurt.count("xess") ? std::string() : std::string("damaged file keeps script rows"), std::string());
    script.calls.clear();
    CHECK_EQ(command("remove-all", "") == 0 && script.calls == "uninstall" && fs::is_empty(lin) ? std::string() : "remove-all takes out what we set up: got " + script.calls, std::string());
    CHECK(command("nope", "") == 64 && command("run", "", "instal") == 64 && command("provision", "xess=removed") == 64);   // xess: a Windows row
    { Args a; a.command = "provision"; a.root = lin; std::string said;   // pin data that cannot be read never ends as done
      const int rc = Command(a, { disk, net, &script, [](const fs::path&) { return std::make_shared<int>(0); }, [](const fs::path&, std::string& t) { t = "{\"xe"; return true; }, [&](const std::string& l) { said += l; } });
      CHECK_EQ(rc == 1 && said == "the pin data is not readable" ? std::string() : "unreadable pin data: got " + std::to_string(rc) + " " + said, std::string()); }
    std::error_code ec; fs::remove_all(root, ec);

    // the plan Setup reads: a GTX 1660 (TU116) on the NVIDIA package wants the DLSS-G port under its chip's unlock; a malformed --gpu is refused
    const Facts gtx = Adapter(L"10DE:2184:NVIDIA GeForce GTX 1660", "NVIDIA", "");
    const std::string js = PlanJson(gtx, PlanProvision(gtx, {}));
    CHECK(js.find("{\"id\": \"dlssg-port\", \"install\": true, \"source\": \"pin:dlssg-port-pin.json#zip.files\", \"unlock\": \"TuringDlssg\", \"community\": true, \"why\": \"applies here\", \"requiredBy\": \"\"}") != std::string::npos);
    pm::JValue v; std::string err;
    CHECK(pm::JsonParse(js, v, err) && v.get("want") && v.get("skipped") && v.get("want")->a.size() + v.get("skipped")->a.size() == size_t(std::count_if(std::begin(kCatalogue), std::end(kCatalogue), [](const Item& i) { return OnOs(i, "windows"); })));
    State u;
    CHECK(!UserChoices("nope=removed", u) && !UserChoices("xess=installed", u) && !UserChoices("xess", u));
    Facts bad;
    CHECK(!AdapterFacts(L"10DE", bad) && !AdapterFacts(L"10DE:zz:x", bad) && AdapterFacts(L"10DE:2184:a:b", bad) && bad.name == L"a:b");
}
