// Module "release_list": the one reader of the signed release list (logic/components/release_list.h), with a checker that takes the list itself as its
// signature: the right one, then one thing wrong at a time; and the download an installed copy came from (bundle.h). Real keys: the updater (BCrypt) and integrations/linux/tests (openssl). No network.
#include "logic_test.h"
#include "../../logic/components/bundle.h"
#include <chrono>
#include <fstream>
#include <map>

LOGIC_MODULE(release_list)
{
    const auto b64 = [](const std::string& s) { return pm::B64({ s.begin(), s.end() }); };
    const std::string key = "<RSAKeyValue><Modulus>" + b64("modulus") + "</Modulus><Exponent>" + b64("exp") + "</Exponent></RSAKeyValue>", sha(64, 'A');
    const pm::Rsa rsa = [](const auto& m, const auto& e, const std::string& data, const auto& sig) {
        return std::string(m.begin(), m.end()) == "modulus" && std::string(e.begin(), e.end()) == "exp" && std::string(sig.begin(), sig.end()) == data ? "" : pm::kNotSigned; };
    const pm::Rsa none = [](const auto&, const auto&, const std::string&, const auto&) { return "no checker here"; };
    const struct { const char* label; std::string data, sig, key; const pm::Rsa& rsa; std::string want; } rows[] = {
        { "the right signature passes, line ends in it too", "list", b64("list") + "\r\n", key, rsa, "" },
        { "a wrong signature is refused", "list", b64("lisT"), key, rsa, pm::kNotSigned },
        { "no signature is refused", "list", "", key, rsa, "the signature is not base64" },
        { "a key that is none is refused", "list", b64("list"), "<html>", rsa, "the release key is not an RSAKeyValue" },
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
    CHECK(!pm::ParseRelease(list(", \"downloads\": " + entry("linux", "abc")), rel, err) && err == "incomplete component linux");
    // an installed copy of v1.0.0 (bundle.json, the key) fetches its own download through the list
    namespace pc = pm::components; namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / ("pm-bundle-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Disk : pc::DiskFs { std::string Hash(const fs::path& f) override { bool there = false; return pc::ReadText(f, there); } } disk;   // a file's hash is its text
    struct Net : pc::Fetch {
        std::map<std::string, std::string> at;
        bool Get(const pc::Pinned& x, const fs::path& to) override { const auto f = at.find(x.url); if (f == at.end()) return false; std::ofstream(to, std::ios::binary) << f->second; return true; }
        bool Unpack(const fs::path&, const std::vector<std::string>& members, const fs::path& to) override { return members.empty() && fs::create_directories(to / "top"); }
    } net; net.rsa = rsa;
    const auto tagged = [&](const char* tag) { return "{\"schema\": 3, \"release\": \"1.0.0\", \"tag\": \"" + std::string(tag) + "\", \"components\": [], \"downloads\": " + entry("linux", sha) + "}"; };
    const std::string good = tagged("v1.0.0"), older = tagged("v0.9.0"), here = "{\"name\": \"linux\", \"version\": \"1.0.0\", \"tag\": \"v1.0.0\", \"folder\": \"top\", \"list\": \"u/release.json\"}";
    std::string mac = here; mac.replace(mac.find("linux"), 5, "macos");
    const struct { const char* label; std::string bundle, list, sig, tar, want; } copies[] = {
        { "its own download, unpacked", here, good, b64(good), sha, "" },
        { "an older list is refused, though signed", here, older, b64(older), sha, "the list is for release v0.9.0, this copy is v1.0.0" },
        { "a list signed by another key is refused", here, good, b64(older), sha, "the list of release v1.0.0 is refused: the signature does not match the release key" },
        { "a changed download is refused", here, good, b64(good), "changed", "linux 1.0.0: its archive is not the expected one" },
        { "no download there", here, good, b64(good), "", "linux 1.0.0: its archive could not be fetched" },
        { "no list there", here, "", b64(good), sha, "the list of release v1.0.0 could not be fetched" },
        { "no signature there", here, good, "", sha, "the list of release v1.0.0 could not be fetched" },
        { "a download the list does not name", mac, good, b64(good), sha, "release v1.0.0 lists no macos 1.0.0" },
        { "a copy that does not say where it is from", "", good, b64(good), sha, "this copy does not say which release it came from; set it up again from a download" },
    };
    for (const auto& c : copies) {
        std::error_code e; fs::remove_all(root, e); fs::create_directories(root); net.at.clear();
        if (!c.bundle.empty()) std::ofstream(root / pc::kBundleFile, std::ios::binary) << c.bundle;
        std::ofstream(root / pc::kKeyFile, std::ios::binary) << key;
        for (const auto& [url, text] : { std::pair{ "u/release.json", c.list }, std::pair{ "u/release.json.sig", c.sig }, std::pair{ "u/a.tar.gz", c.tar } }) if (!text.empty()) net.at[url] = text;
        fs::path dir; const std::string got = pc::BringBundle(root, root / pc::kTemp, disk, net, dir);
        CHECK_EQ(got == c.want && (!got.empty() || fs::is_directory(dir)) ? std::string() : std::string(c.label) + ": got " + got, std::string());
    }
    std::error_code gone; fs::remove_all(root, gone);
}
