// Module "newest": the way of a maker's newer version on the PC (logic/components/newest.h, taken.h) through the component commands, with a made-up maker, a made-up
// player that holds the part and a made-up test of it. Real processes, pages over HTTP and real program files: tests/e2e/newest.py. No network, no registry.
#include "logic_test.h"
#include "../../logic/components/commands.h"
#include <chrono>

namespace {
using namespace pm;
using namespace pm::components;
std::string Sha(const std::string& b) { Sha256 h; h.Update(b.data(), b.size()); return h.HexUpper(); }
std::string Bytes(const fs::path& p) { bool there = false; return ReadText(p, there); }
struct Disk : DiskFs {
    bool held = false;
    std::string Hash(const fs::path& p) override { std::error_code e; return fs::is_regular_file(p, e) ? Sha(Bytes(p)) : ""; }
    std::string Holders(const fs::path&) override { return held ? "player (pid 7)" : ""; }
};
struct Maker : Fetch {   // a file's bytes are its name; list = what its page names
    std::string list, other; int gets = 0, pages = 0, status = 200; discover::Sign sign = discover::Sign::Valid;
    bool Get(const Pinned& p, const fs::path& to) override { ++gets; std::error_code e; fs::create_directories(to.parent_path(), e); std::ofstream(to, std::ios::binary) << discover::Leaf(p.url); return true; }
    int Page(const std::string&, std::string& body) override {
        ++pages; body.clear(); std::istringstream in(list);
        for (std::string v; in >> v;) for (const char* f : { "a-", "b-" }) { const std::string n = f + v + ".dll"; body += "<a href=\"" + n + "#sha256=" + Sha(v == other ? "other bytes" : n) + "\">" + n + "</a>"; }
        return status;
    }
    discover::Sign Signer(const fs::path&, std::string& who) override { who = "Vendor"; return sign; }
};
struct Test : Try {
    fs::path root; std::string bad; int ran = 0;   // bad: the file that does not run here
    std::optional<std::string> After(const std::vector<std::string>&) override { ++ran; for (const char* f : { "pmml/content-model/a.dll", "vapoursynth/b.dll" }) if (!bad.empty() && Bytes(root / f) == bad) return "it does not load"; return ""; }
};
struct Home {   // one install with its command line
    fs::path root; Disk disk; Maker net; Test test; std::string pinned = "1.0", blocked, trust = "hash", driver = "32.1", range = ">=1 <9"; bool two = false; std::vector<std::string> said;
    explicit Home(const char* name) : root(fs::temp_directory_path() / ("pm-newest-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + name)) { test.root = root; }
    ~Home() { std::error_code e; fs::remove_all(root, e); }
    std::string Pins() const {
        const auto row = [&](const char* id, const std::string& folder, const std::string& f) { const std::string n = f + "-" + pinned + ".dll"; return std::string("\"") + id + "\": {\"version\": \"" + pinned + "\", " + (f == "b" || !range.empty() ? "\"accepts\": \"" + (f == "b" ? ">=1 <9" : range) + "\", " : std::string()) + "\"files\": [{\"rel\": \"" + folder + "/" + f + ".dll\", \"url\": \"https://m/" + n + "\", \"sha256\": \"" + Sha(n) + "\", \"size\": " + std::to_string(n.size()) + "}]}, "; };
        return "{" + row("content-model", "pmml/content-model", "a") + row("vapoursynth-python", "vapoursynth", "b") + "\"blocked\": [{\"sha256\": \"" + Sha(blocked) + "\", \"why\": \"it stops films\"}], \"upstream\": [{\"name\": \"m\", \"rows\": [\"content-model\"" + (two ? ", \"vapoursynth-python\"" : "") +
               "], \"trust\": \"" + trust + "\", \"signer\": \"Vendor\", \"feed\": \"https://m/list\", \"form\": \"links\", \"pattern\": \"^[ab]-(?P<v>[0-9.]+)\\\\.dll$\", \"templates\": {\"a\": \"https://m/a-{v}.dll\", \"b\": \"https://m/b-{v}.dll\"}}]}";
    }
    int Run(const std::string& command, const std::string& id = "", const std::string& flag = "") {
        Args a; a.command = command; a.root = root; a.id = id; a.os = "windows"; a.op = "install"; a.look = flag == "look"; a.put = flag == "put"; a.off = flag == "off"; net.shut.clear(); said.clear();
        return Command(a, { disk, net, nullptr, [](const fs::path&) { return std::make_shared<int>(); }, [&](const fs::path&, std::string& t) { t = Pins(); return true; }, [&](const std::string& l) { said.push_back(l); }, {}, &test, [&](Facts&) { return On{ "1.0", driver }; } });
    }
    // what the command said, the file that is there, and what the user reads of a newer one
    std::string Is(int rc) const {
        const auto f = NewestOf(Load(root)).found; const auto t = f.find("content-model");
        return std::to_string(rc) + " " + Bytes(root / "pmml/content-model/a.dll") + (two ? " " + Bytes(root / "vapoursynth/b.dll") : "") + (t == f.end() ? "" : " " + t->second.version + " " + t->second.state);
    }
};
}

LOGIC_MODULE(newest)
{
    for (const auto& [accepts, v, in] : { std::tuple{ "", "3.2", true }, { ">=1.25 <1.31", "1.25", true }, { ">=1.25 <1.31", "1.30.9", true }, { ">=1.25 <1.31", "1.31", false }, { ">=1.25 <1.31", "1.24.4", false }, { ">2 <=3", "2", false }, { ">2 <=3", "3.0", true }, { "1.2", "1.2", false } })
        CHECK_MSG(InRange(accepts, v) == in, "accepts '%s': %s", accepts, v);

    Home pc("one"); int gets = 0, pages = 0, allGets = 0, allPages = 0;   // what the last row fetched and asked
    const auto row = [&](const char* label, int rc, const std::string& want) { std::string t = pc.Is(rc); CHECK_EQ(std::string(label) + ": " + t, std::string(label) + ": " + want); if (t != want) for (const std::string& l : pc.said) printf("    %s\n", l.c_str()); gets = pc.net.gets - allGets; pages = pc.net.pages - allPages; allGets += gets; allPages += pages; };
    row("the list's version", pc.Run("run", "content-model"), "0 a-1.0.dll");
    pc.net.list = "1.0 1.1";
    row("looked only", pc.Run("newest", "", "look"), "0 a-1.0.dll 1.1 click"); CHECK(pc.test.ran == 0);
    pc.disk.held = true;
    row("a player holds it", pc.Run("newest"), "2 a-1.0.dll 1.1 ready"); CHECK_MSG(pc.test.ran == 0, "a test ran beside a film");
    row("it waits", pc.Run("newest", "", "put"), "2 a-1.0.dll 1.1 ready"); pc.disk.held = false;
    row("the player closed: no second download", pc.Run("newest", "", "put"), "0 a-1.1.dll"); CHECK_EQ(gets, 0);
    { const State s = Load(pc.root); const Record& r = s.at("content-model"); CHECK_MSG(!r.trying && r.passed.driver == "32.1" && r.version == "1.1", "passed here: %s", r.version.c_str()); }
    fs::remove(pc.root / "pmml/content-model/a.dll");
    row("Repair brings the version that was taken", pc.Run("run", "content-model"), "0 a-1.1.dll");
    pc.net.list = "1.0 1.1 1.2"; pc.test.bad = "a-1.2.dll";
    row("it does not pass: back", pc.Run("newest"), "1 a-1.1.dll 1.2 failed"); CHECK_EQ(gets, 1);   // the old files came from this PC
    row("not offered again", pc.Run("newest"), "0 a-1.1.dll 1.2 failed"); CHECK_EQ(gets, 0);
    pc.driver = "32.2"; pc.test.bad.clear();
    row("another driver: tried again", pc.Run("newest"), "0 a-1.2.dll");
    pc.net.list = "1.2 9.5";
    row("our core does not take it yet", pc.Run("newest"), "0 a-1.2.dll 9.5 waits"); CHECK_EQ(gets, 0);
    pc.net.list = "1.2 1.3"; pc.blocked = "a-1.3.dll";
    row("blocked by its published hash", pc.Run("newest"), "0 a-1.2.dll 1.3 waits"); CHECK_EQ(gets, 0);
    pc.net.list = "1.2 1.4 1.5"; pc.net.other = "1.5";
    row("not what its source published: the next older one", pc.Run("newest"), "0 a-1.4.dll"); CHECK_EQ(gets, 2);
    { State s = Load(pc.root); Record& r = s.at("content-model"); r.refused.push_back({ FilesId(r), "1.4", "1.0", "32.2", "", "a film stopped", {} }); CHECK(Save(pc.root, s)); }
    row("a player says it failed: the version before", pc.Run("newest", "", "put"), "0 a-1.2.dll 1.4 failed");
    row("and it stays away", pc.Run("newest"), "0 a-1.2.dll 1.5 waits");
    row("back to the tested set", pc.Run("tested"), "0 a-1.0.dll");
    row("no newer ones until that is undone", pc.Run("newest"), "0 a-1.0.dll"); CHECK_EQ(pages, 0);
    pc.Run("tested", "", "off"); pc.net.list = "1.7 1.0"; pc.Run("keep", "content-model");
    row("keep this version", pc.Run("newest"), "0 a-1.0.dll"); CHECK_EQ(pages, 0); pc.pinned = "1.1";
    row("a later list does not move it", pc.Run("run", "content-model"), "0 a-1.0.dll");
    pc.Run("keep", "content-model", "off");
    row("it follows its maker again", pc.Run("newest"), "0 a-1.7.dll");
    pc.pinned = "1.8";
    row("the list is ahead of the maker's page", pc.Run("newest"), "0 a-1.8.dll"); CHECK(NewestOf(Load(pc.root)).taken.empty());
    pc.net.list = "1.9"; pc.net.status = 403;
    row("asked too often", pc.Run("newest"), "0 a-1.8.dll"); CHECK_EQ(pages, 1); pc.net.status = 200;

    Home v("vendor"); v.trust = "vendor"; v.net.list = "1.1"; v.Run("run", "content-model");
    for (const auto& [sign, want] : { std::pair{ discover::Sign::None, "0 a-1.0.dll 1.1 waits" }, { discover::Sign::Unknown, "0 a-1.0.dll 1.1 waits" }, { discover::Sign::Valid, "0 a-1.1.dll" } }) { v.net.sign = sign; CHECK_EQ("signature: " + v.Is(v.Run("newest")), std::string("signature: ") + want); }

    Home two("two"); two.two = true; two.net.list = "1.1"; two.Run("run", "content-model"); two.Run("run", "vapoursynth-python"); std::ofstream(two.root / "vapoursynth/python.exe") << "its mark"; two.test.bad = "b-1.1.dll";
    const auto both = [&](const char* label, const std::string& want) { const std::string t = two.Is(two.Run("newest")); CHECK_EQ(std::string(label) + ": " + t, std::string(label) + ": " + want); if (t != want) for (const std::string& l : two.said) printf("    %s\n", l.c_str()); };
    both("one release, two parts, one bad", "1 a-1.0.dll b-1.0.dll 1.1 failed");
    two.net.list = "1.2"; both("both move", "0 a-1.2.dll b-1.2.dll");

    // a range belongs to the package that moves together: the part without one waits with the part that has one, also where that one is not here
    two.range.clear(); two.net.list = "9.5"; both("one range for the package", "0 a-1.2.dll b-1.2.dll 9.5 waits");
    Home own("own"); own.range.clear(); own.two = true; own.net.list = "9.5"; own.Run("run", "content-model");
    CHECK_EQ("the part with the range is not here: " + own.Is(own.Run("newest")), std::string("the part with the range is not here: 0 a-1.0.dll  9.5 waits"));
    own.two = false; CHECK_EQ("no range and a page of its own: " + own.Is(own.Run("newest")), std::string("no range and a page of its own: 0 a-9.5.dll"));

    // the two newer members of the record: what a newer PushMPC wrote into them stays
    State s; std::string err; CHECK(JsonParse("{\"off\": true, \"later\": [1, 2]}", s.newest, err)); Newest n = NewestOf(s); n.keep = { "xess" }; Put(s, n);
    CHECK_EQ(JsonText(s.newest), std::string("{\"off\": true, \"keep\": [\"xess\"], \"later\": [1, 2]}"));
}
