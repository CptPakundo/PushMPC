// Module "release_list": the one reader of the signed release list (logic/components/release_list.h), with a checker that takes the list itself as its
// signature: the right one, then one thing wrong at a time; and the package of one part from the release an installed copy came from (bundle.h). Real keys: the updater (BCrypt) and integrations/linux/tests (openssl). No network.
#include "logic_test.h"
#include "../../logic/components/own_parts.h"
#include "../../platform/os/file_hash.h"
#include <chrono>
#include <fstream>
#include <map>

LOGIC_MODULE(release_list)
{
    const auto b64 = [](const std::string& s) { return pm::B64({ s.begin(), s.end() }); };
    const std::string key = "<RSAKeyValue><Modulus>" + b64("modulus") + "</Modulus><Exponent>" + b64("exp") + "</Exponent></RSAKeyValue>", spare = "<RSAKeyValue><Modulus>" + b64("spare") + "</Modulus><Exponent>" + b64("exp") + "</Exponent></RSAKeyValue>", sha(64, 'A');
    const pm::Rsa rsa = [](const auto& m, const auto& e, const std::string& data, const auto& sig) {
        return std::string(m.begin(), m.end()) == "modulus" && std::string(e.begin(), e.end()) == "exp" && std::string(sig.begin(), sig.end()) == data ? "" : pm::kNotSigned; };
    const pm::Rsa none = [](const auto&, const auto&, const std::string&, const auto&) { return "no checker here"; };
    const struct { const char* label; std::string data, sig, key; const pm::Rsa& rsa; std::string want; } rows[] = {
        { "the right signature passes, line ends in it too", "list", b64("list") + "\r\n", key, rsa, "" },
        { "a wrong signature is refused", "list", b64("lisT"), key, rsa, pm::kNotSigned },
        { "no signature is refused", "list", "", key, rsa, "the signature is not base64" },
        { "a key that is none is refused", "list", b64("list"), "<html>", rsa, "the release key is not an RSAKeyValue" },
        { "the second key's signature passes", "list", b64("list"), spare + "\n" + key, rsa, "" },
        { "the first key's signature passes beside a second", "list", b64("list"), key + "\n" + spare, rsa, "" },
        { "a third key is none of ours", "list", b64("list"), spare + spare + key, rsa, pm::kNotSigned },
        { "no checker on this system is refused", "list", b64("list"), key, none, "no checker here" },
    };
    for (const auto& r : rows) { const std::string got = pm::CheckSignature(r.data, r.sig, r.key, r.rsa); CHECK_EQ(got == r.want ? std::string() : std::string(r.label) + ": got " + got, std::string()); }
    const auto entry = [&](const char* name, const std::string& hash) { return std::string("[{\"name\": \"") + name + "\", \"version\": \"1.0.0\", \"url\": \"a.tar.gz\", \"sha256\": \"" + hash + "\"}]"; };
    const auto list = [&](const std::string& rest) { return "{\"schema\": 3, \"release\": \"1.0.0\", \"tag\": \"v1.0.0\", \"repository\": \"https://h/r/\", \"components\": " + entry("filter", sha) + rest + "}"; };
    pm::Release rel; std::string err;
    CHECK(pm::ParseRelease(list(", \"downloads\": " + entry("linux", sha)), rel, err) && rel.components.size() == 1 && rel.downloads.size() == 1 && rel.downloads[0].name == "linux" && rel.find("filter") && !rel.find("linux"));
    CHECK_EQ(pm::ResolveUrl("https://h/latest/release.json", rel, "a.tar.gz") + " " + pm::ResolveUrl("file:///d/release.json", rel, "a.tar.gz") + " " + pm::ResolveUrl("C:\\d\\release.json", rel, "a.zip") + " " + pm::ResolveUrl("https://h/release.json", rel, "https://o/b"),
             std::string("https://h/r/releases/download/v1.0.0/a.tar.gz file:///d/a.tar.gz C:\\d\\a.zip https://o/b"));
    CHECK(pm::ParseRelease(list(""), rel, err) && rel.downloads.empty());   // a list without tarballs is a list
    CHECK_EQ(pm::ParseRelease(list(", \"downloads\": " + entry("linux", "abc")), rel, err) && rel.components.size() == 1 && rel.downloads.empty() && rel.skipped == std::vector<std::string>{ "linux" } ? "an entry without a hash is skipped alone" : "refused: " + err, std::string("an entry without a hash is skipped alone"));
    const auto head = [&](const char* nums) { return std::string("{") + nums + ", \"release\": \"9.0.0\", \"new\": {\"x\": [1]}, \"components\": " + entry("filter", sha) + "}"; };
    CHECK_EQ(pm::ParseRelease(head("\"schema\": 9, \"oldest\": 3"), rel, err) && rel.find("filter") ? "a list from the future is read" : "refused: " + err, std::string("a list from the future is read"));
    CHECK(!pm::ParseRelease(head("\"schema\": 9, \"oldest\": 9"), rel, err) && err == pm::components::kSayTooNew && !pm::ParseRelease(head("\"schema\": 9"), rel, err) && err == pm::components::kSayTooNew);
    // the rows a list brings to an updater that was not built with them, on a PC with the app 1.0.0
    const auto brings = [&](const std::string& facts, const char* app = "1.0.0", const char* minApp = "") {
        std::string e = "[{\"name\": \"app\", \"version\": \"2\", \"url\": \"a\", \"sha256\": \"" + sha + "\"}", t; size_t n = 0;
        for (size_t at = 0; at < facts.size(); at = n + 1) { n = (std::min)(facts.find('\n', at), facts.size()); e += ", {\"version\": \"1\", \"url\": \"a\", \"sha256\": \"" + sha + "\", " + facts.substr(at, n - at) + "}"; }
        if (!pm::ParseRelease("{\"schema\": 3, \"release\": \"2\", \"minApp\": \"" + std::string(minApp) + "\", \"components\": " + e + "]}", rel, err)) return err;
        const pm::Offer o = pm::Offered(rel, pm::components::kRows, { "windows", "x64", "RTX 50", app }, [](const auto&) { return std::string(); });
        for (size_t i = std::size(pm::components::kRows); i < o.rows.size(); i++) t += std::string(o.rows[i].id) + "@" + o.rows[i].folder + " ";
        for (const auto& w : o.refused) t += w.substr(0, w.find(':')) + "; ";
        return t + std::to_string(o.entries.size()); };
    const std::string part = "\"kind\": \"built\", \"check\": \"none\", \"requires\": [\"core\"], ";
    const struct { const char* label; std::string facts; const char* want; } brought[] = {
        { "a part nobody here knows comes with its row", "\"name\": \"pack\", \"folder\": \"pack\", " + part + "\"new\": 1", "pack@pack 2" },
        { "it may lie below a known part's folder", "\"name\": \"nv\", \"folder\": \"runtime/nv\", " + part + "\"cards\": [\"RTX 50\"]", "nv@runtime/nv 2" },
        { "one that requires a later one", "\"name\": \"b\", \"folder\": \"b\", \"kind\": \"built\", \"check\": \"none\", \"requires\": [\"a\"]\n\"name\": \"a\", \"folder\": \"a\", " + part + "\"os\": [\"windows\"]", "a@a b@b 3" },
        { "for another card, system or processor: not here", "\"name\": \"a\", \"folder\": \"a\", " + part + "\"cards\": [\"RX 9000\"]\n\"name\": \"b\", \"folder\": \"b\", " + part + "\"os\": [\"linux\"]\n\"name\": \"c\", \"folder\": \"c\", " + part + "\"arch\": [\"arm64\"]", "1" },
        { "it requires a part nobody knows: refused", "\"name\": \"a\", \"folder\": \"a\", \"kind\": \"built\", \"check\": \"none\", \"requires\": [\"zz\"]", "a waits; 1" },
        { "an unknown kind: refused", "\"name\": \"a\", \"folder\": \"a\", \"kind\": \"grown\", \"check\": \"none\"", "a is of a kind this version does not know; 1" },
    };
    for (const auto& b : brought) CHECK_EQ(std::string(b.label) + ": " + brings(b.facts), std::string(b.label) + ": " + b.want);
    for (const char* folder : { "../core2", "C:/x", "/x", "a/../../x", "core", "CORE", "core/", "core.", "runtime", "previous/x", "staging", ".", "" }) {
        const std::string label = std::string("a folder outside the install root is refused, '") + folder + "': ";
        CHECK_EQ(label + brings("\"name\": \"a\", \"folder\": \"" + std::string(folder) + "\", " + part + "\"os\": []"), label + "a is refused; 1"); }
    CHECK_EQ("an app older than the list asks for gets the app alone: " + brings("\"name\": \"core\", " + part + "\"os\": []", "1.0.0", "2.0.0") + " " + brings("\"name\": \"core\", " + part + "\"os\": []", "2.0.0", "2.0.0"), std::string("an app older than the list asks for gets the app alone: 1 2"));
    // one part per processor: each takes its own; Windows on Arm takes the x64 one only where there is no own one, x64 never the other
    const auto one = [&](const char* name, const char* arch) { return std::string("{\"name\": \"") + name + "\", \"version\": \"1\", \"url\": \"" + name + "-" + arch + "\", \"sha256\": \"" + sha + "\"" + (*arch ? std::string(", \"arch\": [\"") + arch + "\"]" : "") + "}"; };
    const std::string parts = "{\"schema\": 3, \"release\": \"1\", \"tag\": \"v1\", \"components\": [" + one("any", "") + ", " + one("both", "x64") + ", " + one("both", "arm64") + ", " + one("one", "x64") + ", " + one("arm", "arm64") + "]}";
    for (const auto& [pc, want] : { std::pair{ "x64", "any- both-x64 one-x64 " }, std::pair{ "arm64", "any- both-arm64 one-x64 arm-arm64 " } }) {
        std::string got; CHECK(pm::ParseRelease(parts, rel, err)); rel.For(pc, "windows");
        for (const auto& c : rel.components) got += c.url + " ";
        CHECK_EQ(got, std::string(want));
    }
    namespace pc = pm::components;
    {   // one id on two systems: each plans its own entry only, on Arm too, and a PC that has the other's version has nothing to do
        const auto both = [&](const char* arch) { return "{\"schema\": 3, \"release\": \"2\", \"tag\": \"v2\", \"components\": [{\"name\": \"vlc\", \"version\": \"2\", \"url\": \"win\", \"sha256\": \"" + sha + "\", \"os\": [\"windows\"], \"arch\": [\"x64\"]}, {\"name\": \"vlc\", \"version\": \"3\", \"url\": \"lin\", \"sha256\": \"" + sha + "\", \"os\": [\"linux\"], \"arch\": [\"" + std::string(arch) + "\"]}]}"; };
        const auto plans = [&](const char* os, const char* pcArch, const char* arch) {
            CHECK(pm::ParseRelease(both(arch), rel, err)); rel.For(pcArch, os); const pc::OwnTable own = pc::OwnRows(pc::kCatalogue, os, pcArch);
            const pm::update::Rows rows = std::string_view(os) == "windows" ? pm::update::Rows(pc::kRows) : pm::update::Rows(own.rows);
            const pm::Offer o = pm::Offered(rel, rows, { os, pcArch, "", "1" }, [](const auto&) { return std::string(); }); std::string t;
            for (const auto& c : pm::update::Plan(rows, o.entries, [](const pc::Row& r) { pm::update::Installed i; i.present = std::string_view(r.id) == "vlc"; i.version = "1"; return i; }).changes) t += std::string(rows[c.row].folder) + " " + c.entry.version + " " + rel.find("vlc")->url + ";";
            return t; };
        CHECK_EQ("each system its own: " + plans("windows", "x64", "x64") + " | " + plans("linux", "x64", "x64") + " | " + plans("windows", "arm64", "arm64") + " | " + plans("linux", "arm64", "x64") + " | " + plans("macos", "arm64", "arm64"),
                 std::string("each system its own: vlc 2 win; | parts/vlc 3 lin; | vlc 2 win; |  | "));
    }
    // an installed copy of v1.0.0 (bundle.json, the key) fetches one part of its own release through the list
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / ("pm-bundle-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Disk : pc::DiskFs { std::string Hash(const fs::path& f) override { bool there = false; return pc::ReadText(f, there); } } disk;   // a file's hash is its text
    struct Net : pc::Fetch {
        std::map<std::string, std::string> at;
        bool Get(const pc::Pinned& x, const fs::path& to) override { const auto f = at.find(x.url); if (f == at.end()) return false; std::ofstream(to, std::ios::binary) << f->second; return true; }
        bool Unpack(const fs::path&, const std::vector<std::string>& members, const fs::path& to) override { return members.empty() && fs::create_directories(to) | true; }
    } net; net.rsa = rsa;
    const auto tagged = [&](const char* tag) { return "{\"schema\": 3, \"release\": \"1.0.0\", \"tag\": \"" + std::string(tag) + "\", \"components\": [{\"os\": [\"linux\"], " + entry("vlc", sha).substr(2) + "}"; };
    const std::string good = tagged("v1.0.0"), older = tagged("v0.9.0"), here = "{\"name\": \"linux\", \"version\": \"1.0.0\", \"tag\": \"v1.0.0\", \"folder\": \"top\", \"list\": \"u/release.json\"}";
    const struct { const char* label; std::string bundle, list, sig, tar, want; } copies[] = {
        { "its own package, unpacked into its folder", here, good, b64(good), sha, "" },
        { "an older list is refused, though signed", here, older, b64(older), sha, "the list is for release v0.9.0, this copy is v1.0.0" },
        { "a list signed by another key is refused", here, good, b64(older), sha, "the list of release v1.0.0 is refused: the signature does not match the release key" },
        { "a changed download is refused", here, good, b64(good), "changed", "its archive is not the expected one" },
        { "no download there", here, good, b64(good), "", "its archive could not be fetched" },
        { "no list there", here, "", b64(good), sha, "the list of release v1.0.0 could not be fetched" },
        { "no signature there", here, good, "", sha, "the list of release v1.0.0 could not be fetched" },
        { "a copy that does not say where it is from", "", good, b64(good), sha, "this copy does not say which release it came from; set it up again from a download" },
    };
    for (const auto& c : copies) {
        std::error_code e; fs::remove_all(root, e); fs::create_directories(root); net.at.clear();
        if (!c.bundle.empty()) std::ofstream(root / pc::kBundleFile, std::ios::binary) << c.bundle;
        std::ofstream(root / pc::kKeyFile, std::ios::binary) << key;
        for (const auto& [url, text] : { std::pair{ "u/release.json", c.list }, std::pair{ "u/release.json.sig", c.sig }, std::pair{ "u/a.tar.gz", c.tar } }) if (!text.empty()) net.at[url] = text;
        fs::path dir; const std::string got = pc::BringUnit(root, pc::kCatalogue, pc::kCatalogue[pc::CatalogueIndex("vlc", "linux")], root / pc::kTemp, disk, net, dir, "x64", "linux");
        if (c.want.empty()) CHECK_EQ(pc::BringUnit(root, pc::kCatalogue, pc::kCatalogue[pc::CatalogueIndex("vlc", "windows")], root / pc::kTemp, disk, net, dir, "", "windows"), std::string("release v1.0.0 has no such package"));   // the other system's entry is not taken for it
        CHECK_EQ(got == c.want && (!got.empty() || fs::is_directory(dir / "parts/vlc")) ? std::string() : std::string(c.label) + ": got " + got, std::string());
    }
    {   // a player that runs keeps its part until it ends: nothing moves, the package waits beside it, and the run after that takes it; a file the new version no longer has goes, the user's beside it stays
        std::error_code e; fs::remove_all(root, e); const auto put = [&](const fs::path& f, const std::string& text) { fs::create_directories(f.parent_path()); std::ofstream(f, std::ios::binary) << text; };
        const auto package = [&](const char* v) { put(root / "scratch", "body" + std::string(v)); return "version=" + std::string(v) + "\nfile " + pm::FileHash(root / "scratch") + " 5 m.so\n" + (*v == '1' ? "file " + pm::FileHash(root / "scratch") + " 5 old.so\n" : ""); };
        const auto hash = [&](const std::string& text) { put(root / "scratch", text); return pm::FileHash(root / "scratch"); };
        put(root / pc::kKeyFile, key); for (const char* at : { "parts/vlc", "parts/mpvnative", "parts/apps" }) { put(root / at / "m.so", "body1"); put(root / at / "old.so", "body1"); put(root / at / "mine.conf", "the user's"); put(root / at / "manifest.txt", package("1")); }
        { pc::State s; for (const char* id : { "vlc", "mpv-engine", "native", "apps" }) s[id].Set(pc::Status::Installed, pc::By::Auto, ""); CHECK(pc::Save(root, s)); }
        struct Held : pc::DiskFs { std::string who; std::string Hash(const fs::path& f) override { return pm::FileHash(f); } pm::update::Users Holders(const std::vector<fs::path>&) override { return { who }; } } held;
        struct Tar : Net { std::string body; bool Unpack(const fs::path&, const std::vector<std::string>&, const fs::path& to) override { std::ofstream(to / "m.so", std::ios::binary) << "body2"; std::ofstream(to / "manifest.txt", std::ios::binary) << body; return true; } } tar; tar.rsa = rsa; tar.body = package("2");
        struct Step : pc::Verb { std::string runs; int Run(const char*, const pc::Item& it, bool) override { runs += std::string(" ") + it.id; return 0; } } step;   // native and apps stand on mpv-engine: their scripts copy its files
        const auto is = [&](const char* id) { return "{\"name\": \"" + std::string(id) + "\", \"version\": \"2\", \"url\": \"a.tar.gz\", \"sha256\": \"" + hash("archive") + "\", \"manifestSha256\": \"" + hash(package("2")) + "\", \"os\": [\"linux\"]}"; };
        const std::string listed = "{\"schema\": 3, \"release\": \"2\", \"tag\": \"v2\", \"components\": [" + is("vlc") + ", " + is("mpv-engine") + "]}";
        tar.at = { { "u/release.json", listed }, { "u/release.json.sig", b64(listed) }, { "u/a.tar.gz", "archive" } };
        std::string said; const auto run = [&](const char* who) { held.who = who; said.clear(); bool there = false; pc::UpdateAsk a{ root, "linux", "x64", "u/release.json" };
            const int rc = pc::UpdateOwn(a, { held, tar, step, [&](const std::string& l) { said += l.substr(0, l.find("\", \"release")); } }); return std::to_string(rc) + " " + said + " " + pc::ReadText(root / "parts/vlc/m.so", there) + " runs" + step.runs + "; "; };
        std::string all; for (const char* who : { "vlc (pid 7)", "", "" }) all += run(who);   // one after the other
        CHECK_EQ("held, free, again: " + all,
                 std::string("held, free, again: 2 {\"update\": \"held body1 runs; 0 {\"update\": \"done body2 runs mpv-engine native apps vlc; 0 {\"update\": \"uptodate body2 runs mpv-engine native apps vlc; "));
        CHECK_EQ(std::string(fs::exists(root / "parts/vlc/old.so") ? "the dropped file stays" : "the dropped file is gone") + (fs::exists(root / "parts/vlc/mine.conf") ? ", the user's stays" : ", the user's is gone"), std::string("the dropped file is gone, the user's stays"));
    }
    {   // no release yet is no fault; a list that cannot be read, a release without its files and another address that leads nowhere are
        struct Site : Net { std::string all; int Page(const std::string&, std::string& body) override { body = all; return all.empty() ? 0 : 200; } } web; struct Step : pc::Verb { int Run(const char*, const pc::Item&, bool) override { return 0; } } step;
        std::error_code e; fs::remove_all(root, e); fs::create_directories(root); std::ofstream(root / pc::kKeyFile, std::ios::binary) << key;
        const auto says = [&](const char* all, const char* feed) { web.all = all; std::string said; const int rc = pc::UpdateOwn({ root, "linux", "x64", feed }, { disk, web, step, [&](const std::string& l) { said = l.substr(12, l.find('"', 12) - 12); } }); return said + " " + std::to_string(rc); };
        const struct { const char *label, *all, *feed, *want; } rows[] = { { "none", "[]", pm::names::kDefaultFeedA, "none 0" }, { "a draft and an early one", "[{\"draft\": true}, {\"prerelease\": true}]", pm::names::kDefaultFeedA, "none 0" },
            { "one is out", "[{\"prerelease\": true}, {\"tag_name\": \"v1\"}]", pm::names::kDefaultFeedA, "error 1" }, { "no answer", "", pm::names::kDefaultFeedA, "error 1" }, { "no list", "{\"message\": \"limit\"}", pm::names::kDefaultFeedA, "error 1" }, { "another address", "[]", "u/none.json", "error 1" } };
        for (const auto& r : rows) CHECK_EQ(std::string(r.label) + ": " + says(r.all, r.feed), std::string(r.label) + ": " + r.want);
        std::string err; CHECK(pm::Releases("[{\"draft\": true}, {\"prerelease\": true}]", true, err)->size() == 1 && !pm::Releases("{}", true, err) && !err.empty());
    }
    std::error_code gone; fs::remove_all(root, gone);
}
