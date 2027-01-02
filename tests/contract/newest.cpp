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
struct Off {};   // the PC is switched off
struct Disk : DiskFs {
    bool held = false, plays = false, film = false; int walks = 0; std::function<void()> walked; std::string heldIn; int left = -1;   // heldIn: this folder alone; plays: a player runs, and has none of the part's files open; film: it plays, by its record; walks: so often every program was looked at, walked: and this happened then; left: so many more steps on the disk, then the PC goes off (-1 = it stays on)
    void Step() { if (left >= 0 && left-- == 0) throw Off{}; }
    bool Move(const fs::path& a, const fs::path& b) override { Step(); return DiskFs::Move(a, b); }
    void Remove(const fs::path& p) override { Step(); DiskFs::Remove(p); }
    bool RemoveFile(const fs::path& p) override { Step(); return DiskFs::RemoveFile(p); }
    bool Write(const fs::path& p, const std::string& text) override { Step(); return DiskFs::Write(p, text); }
    std::string Hash(const fs::path& p) override { std::error_code e; return fs::is_regular_file(p, e) ? Sha(Bytes(p)) : ""; }
    update::Users Holders(const std::vector<fs::path>& at) override { return { held || std::any_of(at.begin(), at.end(), [&](const fs::path& p) { return !heldIn.empty() && p.filename() == heldIn; }) ? "player (pid 7)" : "" }; }
    update::Users Films() override { return { film ? "kodi (pid 8)" : "" }; }
    update::Users Playing() override { walks++; if (walked) walked(); return { held || plays ? "player (pid 7)" : film ? "kodi (pid 8)" : "" }; }
};
struct Maker : Fetch {   // a file's bytes are its name; list = what its page names
    std::string list, other; int gets = 0, pages = 0, status = 200; bool down = false;   // down: no network
    discover::Sign sign = discover::Sign::Valid; std::string ext = ".dll", place;   // ext .zip: the file lies in a package, below this folder of it ({v} = its version)
    bool Unpack(const fs::path& arc, const std::vector<std::string>& members, const fs::path& to) override {
        const std::string all = Bytes(arc), name = all.substr(0, all.size() - ext.size()); std::string in = name + "/" + place; if (const size_t v = in.find("{v}"); v != in.npos) in.replace(v, 3, name.substr(2));
        for (const std::string& m : members) if (m.compare(0, in.size(), in) == 0) { std::error_code e; fs::create_directories((to / m).parent_path(), e); std::ofstream(to / m, std::ios::binary) << name << ".dll"; } else if (!quiet) return false;
        return true;
    }
    bool quiet = false;   // the unpacker does not say that a member is missing
    bool Get(const Pinned& p, const fs::path& to) override { if (down) return false; ++gets; std::error_code e; fs::create_directories(to.parent_path(), e); std::ofstream(to, std::ios::binary) << discover::Leaf(p.url); return true; }
    int Page(const std::string&, std::string& body) override {
        if (down) return 0;
        ++pages; body.clear(); std::istringstream in(list);
        for (std::string v; in >> v;) for (const char* f : { "a-", "b-" }) { const std::string n = f + v + ext; body += "<a href=\"" + n + "#sha256=" + Sha(v == other ? "other bytes" : n) + "\">" + n + "</a>"; }
        return status;
    }
    discover::Sign Signer(const fs::path&, std::string& who) override { who = "Vendor"; return sign; }
};
struct Test : Try {
    fs::path root; std::string bad, black, reset, crash; update::Trials trials; mutable int runs = 0; int ran = 0; update::Said said = update::Said::Runs; bool cut = false; std::string on; std::function<void()> during; std::string card; int asked = 0;   // card: why it may not begin; asked: so often that was asked; during: what happens while the new files are tried; on: the one card it is black on, "" = each; bad: the file that does not run here; said: of the others; cut: because a clock ended their test
    // black: the file with which the engine's own method makes a black picture; the self-test's report of it goes the updater's way; reset: with which the graphics device goes away; crash: with which the self-test ends
    // before it has said a word. The core leaves its notes there as in a film
    update::Methods Self(const std::string& card, const std::set<std::string>& methods) const {
        update::Methods r; const std::string is = Bytes(root / "pmml/graphs/anime-sr/a.dll"); const State s = Load(root); const Record* core = Find(s, "core"); ++runs;
        if (core) for (const std::string& m : methods) WriteNote(root, { "core", "test-" + std::to_string(runs), is == crash ? kStarted : kPassed, m.substr(m.find('/') + 1), FilesId(*core), "1.0", "32.1", "2026-12-16T00:00:" + std::to_string(10 + runs) + "Z", "", "" });
        if (is == crash) return r;
        for (const std::string& m : methods) r[m] = is == reset ? "device lost; it does not run at picture 1" : (is == black || black == "*") && (on.empty() || on == card) ? "refused; its picture is black" : "pass; artcnn"; return r; }
    void Before(const std::vector<std::string>& ids) override { if (!black.empty()) trials.Before(Served(ids), [&](const std::string& card, const std::string&, const std::set<std::string>& m) { return Self(card, m); }); }
    std::string Waits() override { ++asked; return card; }
    update::Word After(const std::vector<std::string>& ids) override { ++ran; if (during) during(); if (!black.empty()) return trials.After(Served(ids), [&](const std::string& card, const std::string&, const std::set<std::string>& m) { return Self(card, m); }); for (const char* f : { "pmml/graphs/anime-sr/a.dll", "vapoursynth/b.dll" }) if (!bad.empty() && Bytes(root / f) == bad) return { update::Said::Lost, "it does not load" }; return { said, "", said == update::Said::Runs ? std::map<std::string, update::Methods>{ { "", { { "core/anime.artcnn", "pass; artcnn" } } } } : std::map<std::string, update::Methods>{}, "", cut }; }
};
constexpr int kOff = 99;   // the exit code of a run the PC went off in
struct Home {   // one install with its command line
    fs::path root; Disk disk; Maker net; Test test; std::string pinned = "1.0", blocked, trust = "hash", driver = "32.1", range = ">=1 <9", number; bool two = false, pair = false, huge = false, nameless = false, page = true, extra = false; std::vector<std::string> said, cards{ "" }; std::wstring gpu;   // huge: its files are larger than any disk; nameless: the list says no version of its parts; page: its maker has one; extra: the list names one more part, which is not here; gpu: the first card's name
    explicit Home(const char* name) : root(fs::temp_directory_path() / ("pm-newest-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + name)) {
        test.root = root; fs::create_directories(root);
        State s; Record& r = s["onnxruntime"]; r.Set(Status::Installed, By::Auto, ""); r.version = "1.0"; r.files = { { "pmml/ort.dll", 1, "AA", {} } }; Save(root, s);   // what the part under test needs
    }
    ~Home() { std::error_code e; fs::remove_all(root, e); }
    std::string Pins() const {
        const auto row = [&](const char* id, const std::string& folder, const std::string& f) { const std::string n = f + "-" + pinned + ".dll"; return std::string("\"") + id + "\": {" + (nameless ? "" : "\"version\": \"" + (f == "b" && !number.empty() ? number : pinned) + "\", ") + (f == "b" || !range.empty() ? "\"accepts\": \"" + (f == "b" ? ">=1 <9" : range) + "\", " : std::string()) + "\"files\": [{\"rel\": \"" + folder + "/" + f + ".dll\", \"url\": \"https://m/" + n + "\", \"sha256\": \"" + Sha(n) + "\", \"size\": " + (huge ? "1e18" : std::to_string(n.size())) + "}" + (pair && f == "a" ? ", {\"rel\": \"" + folder + "/b.dll\", \"url\": \"https://m/b-" + pinned + ".dll\", \"sha256\": \"" + Sha("b-" + pinned + ".dll") + "\", \"size\": " + std::to_string(n.size()) + "}" : std::string()) + "]}, "; };
        if (net.ext == ".zip") { const std::string z = "a-" + pinned; return "{\"artcnn\": {\"version\": \"" + pinned + "\", \"url\": \"https://m/" + z + ".zip\", \"sha256\": \"" + Sha(z + ".zip") + "\", \"size\": 9, \"files\": [{\"rel\": \"pmml/graphs/anime-sr/a.dll\", \"from\": \"" + z + "/app/a.dll\", \"sha256\": \"" + Sha(z + ".dll") + "\", \"size\": 9}]}, "
            "\"blocked\": [], \"upstream\": [{\"name\": \"m\", \"rows\": [\"artcnn\"], \"trust\": \"hash\", \"feed\": \"https://m/list\", \"form\": \"links\", \"pattern\": \"^a-(?P<v>[0-9.]+)\\\\.zip$\", \"carry\": [\"https://m/a-{v}.zip\", \"a-{v}/app/\", \"a-{v}/versions/{v}/\"]}]}"; }
        return "{" + row("artcnn", "pmml/graphs/anime-sr", "a") + row("vapoursynth-python", "vapoursynth", "b") + (extra ? "\"content-model\": {\"version\": \"1.0\", \"files\": [{\"rel\": \"pmml/content-model/c.dll\", \"url\": \"https://m/c-1.0.dll\", \"sha256\": \"" + Sha("c-1.0.dll") + "\", \"size\": 9}]}, " : std::string()) + "\"blocked\": [{\"sha256\": \"" + Sha(blocked) + "\", \"why\": \"it stops films\"}], \"upstream\": [{\"name\": \"m\", \"rows\": [\"artcnn\"" + (two ? ", \"vapoursynth-python\"" : "") +
               "], \"trust\": \"" + trust + "\", \"signer\": \"Vendor\", " + (page ? "\"feed\": \"https://m/list\", " : "") + "\"form\": \"links\", \"pattern\": \"^[ab]-(?P<v>[0-9.]+)\\\\.dll$\", \"templates\": {\"a\": \"https://m/a-{v}.dll\", \"b\": \"https://m/b-{v}.dll\"}}]}";
    }
    // the core that is here says which bytes of the part's second file it knows, the first of them and what it takes besides
    void Core(const std::string& knows, const std::string& also = "", const std::string& card = "") const {
        fs::create_directories(root / "core"); std::ofstream(root / "core" / kManifestFile, std::ios::binary) << "version=1\ncontract={\"knows\": [{\"feature\": \"High\", " << (card.empty() ? "" : "\"cards\": [\"" + card + "\"], ") << "\"file\": \"pmml/graphs/anime-sr/b.dll\", \"sha256\": \"" << Sha("b-" + knows + ".dll") << "\""
            << (also.empty() ? "" : ", \"also\": [\"" + Sha("b-" + also + ".dll") + "\"]") << "}]}\n"; }
    int Run(const std::string& command, const std::string& id = "", const std::string& flag = "") {
        Args a; a.command = command; a.root = root; a.id = id; a.os = "windows"; a.op = "install"; a.look = flag == "look"; a.put = flag == "put"; a.off = flag == "off"; if (flag == "auto") a.op = "repair", a.by = By::Auto; if (flag == "take") a.ids = id; if (flag == "list") a.gpu = L"10DE:2B85:test GPU"; net.shut.clear(); net.silent.clear(); net.heard.clear(); said.clear();
        try { return Command(a, { disk, net, nullptr, [](const fs::path&) { return std::make_shared<int>(); }, [&](const fs::path&, std::string& t) { t = Pins(); return true; }, [&](const std::string& l) { said.push_back(l); }, [](const fs::path& r) { TakeNotes(r, r, [](const std::string&) { return false; }); }, &test, [&](Facts& f) { if (!gpu.empty()) f.vendor = 0x10DE, f.name = gpu; std::vector<On> all; for (const std::string& c : cards) all.push_back({ "1.0", driver, c }); return all; } }); } catch (const Off&) { return kOff; }
    }
    // what the command said, the file that is there, and what the user reads of a newer one
    std::string Is(int rc) const {
        const auto f = NewestOf(Load(root)).found; const auto t = f.find("artcnn");
        return std::to_string(rc) + " " + Bytes(root / "pmml/graphs/anime-sr/a.dll") + (two ? " " + Bytes(root / "vapoursynth/b.dll") : pair ? " " + Bytes(root / "pmml/graphs/anime-sr/b.dll") : "") + (t == f.end() ? "" : " " + t->second.version + " " + t->second.state);
    }
};
}

LOGIC_MODULE(newest)
{
    for (const auto& [accepts, v, in] : { std::tuple{ "", "3.2", true }, { ">=1.25 <1.31", "1.25", true }, { ">=1.25 <1.31", "1.30.9", true }, { ">=1.25 <1.31", "1.31", false }, { ">=1.25 <1.31", "1.24.4", false }, { ">2 <=3", "2", false }, { ">2 <=3", "3.0", true }, { "1.2", "1.2", false } })
        CHECK_MSG(InRange(accepts, v) == in, "accepts '%s': %s", accepts, v);

    for (const bool quiet : { false, true }) {   // a package that keeps its files in one of two places, by turns: each version is taken from where it has them; a third place nobody knows is refused, and what is here stays
        Home h(quiet ? "place-quiet" : "place"); h.net.ext = ".zip"; h.net.quiet = quiet; h.net.place = "app/"; std::string got = h.Is(h.Run("run", "artcnn"));
        for (const char* const to : { "versions/{v}/", "app/", "elsewhere/" }) { h.net.place = to; h.net.list += h.net.list.empty() ? "1.0 1.1" : h.net.list == "1.0 1.1" ? " 1.2" : " 1.3"; got += ", " + h.Is(h.Run("newest")); }
        CHECK_EQ(got, "0 a-1.0.dll, 0 a-1.1.dll, 0 a-1.2.dll, 0 a-1.2.dll 1.3 waits");
        if (got.find("a-1.2.dll 1.3") == got.npos) for (const std::string& l : h.said) printf("    %s\n", l.c_str());
    }
    Home pc("one"); int gets = 0, pages = 0, allGets = 0, allPages = 0;   // what the last row fetched and asked
    const auto row = [&](const char* label, int rc, const std::string& want) { std::string t = pc.Is(rc); CHECK_EQ(std::string(label) + ": " + t, std::string(label) + ": " + want); if (t != want) for (const std::string& l : pc.said) printf("    %s\n", l.c_str()); gets = pc.net.gets - allGets; pages = pc.net.pages - allPages; allGets += gets; allPages += pages; };
    row("the list's version", pc.Run("run", "artcnn"), "0 a-1.0.dll");
    pc.net.list = "1.0 1.1";
    row("looked only", pc.Run("newest", "", "look"), "0 a-1.0.dll 1.1 click"); CHECK(pc.test.ran == 0);
    pc.disk.held = true;
    row("a player holds it", pc.Run("newest"), "2 a-1.0.dll 1.1 ready"); CHECK_MSG(pc.test.ran == 0, "a test ran beside a film");
    row("it waits", pc.Run("newest", "", "put"), "2 a-1.0.dll 1.1 ready"); pc.disk.held = false;
    row("the player closed: no second download", pc.Run("newest", "", "put"), "0 a-1.1.dll"); CHECK_EQ(gets, 0);
    { const State s = Load(pc.root); const Record& r = s.at("artcnn"); CHECK_MSG(!r.trying && r.passed.driver == "32.1" && r.version == "1.1", "passed here: %s", r.version.c_str()); }
    fs::remove(pc.root / "pmml/graphs/anime-sr/a.dll");
    row("Repair brings the version that was taken", pc.Run("run", "artcnn"), "0 a-1.1.dll");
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
    { State s = Load(pc.root); Record& r = s.at("artcnn"); r.refused.push_back({ FilesId(r), "1.4", "1.0", "32.2", "", "a film stopped", {} }); CHECK(Save(pc.root, s)); }
    row("a player says it failed: the version before", pc.Run("newest", "", "put"), "0 a-1.2.dll 1.4 failed");
    row("and it stays away", pc.Run("newest"), "0 a-1.2.dll 1.5 waits");
    row("back to the tested set", pc.Run("tested"), "0 a-1.0.dll");
    row("no newer ones until that is undone", pc.Run("newest"), "0 a-1.0.dll"); CHECK_EQ(pages, 0);
    pc.Run("tested", "", "off"); pc.net.list = "1.7 1.0"; pc.Run("keep", "artcnn");
    row("keep this version", pc.Run("newest"), "0 a-1.0.dll"); CHECK_EQ(pages, 0); pc.pinned = "1.1";
    row("a later list does not move it", pc.Run("run", "artcnn"), "0 a-1.0.dll");
    pc.Run("keep", "artcnn", "off");
    row("it follows its maker again", pc.Run("newest"), "0 a-1.7.dll");
    pc.pinned = "1.8"; pc.disk.plays = true; const int tests = pc.test.ran;
    row("the list is ahead of the maker's page, a film plays", pc.Run("newest"), "2 a-1.7.dll 1.8 ready"); CHECK_EQ(gets, 1); CHECK_EQ(pc.test.ran, tests);   // its folder is free: its test must not run beside a film
    row("the film goes on: loaded once", pc.Run("newest"), "2 a-1.7.dll 1.8 ready"); CHECK_EQ(gets, 0); pc.disk.plays = false;
    row("the film is over", pc.Run("newest", "", "put"), "0 a-1.8.dll"); CHECK_EQ(gets, 0); CHECK(NewestOf(Load(pc.root)).taken.empty());
    pc.net.list = "1.9"; pc.net.status = 403;
    row("asked too often", pc.Run("newest"), "0 a-1.8.dll"); CHECK_EQ(pages, 1); pc.net.status = 200;

    {   // a host without a clock of its own: the makers' pages once a day, and again where a version that is out did not come
        Home day("day"); std::string t; const auto due = [&](const char* what) { t += std::string(t.empty() ? "" : ", ") + what + (Due(day.root) ? " yes" : " no"); }; const auto looked = [&](const std::string& when) { State s = Load(day.root); Newest n = NewestOf(s); n.looked = when; Put(s, n); Save(day.root, s); };
        day.Run("run", "artcnn"); due("never"); day.net.list = "1.1"; day.net.down = true; day.Run("newest"); due("no network"); day.net.down = false; day.Run("newest"); due("just now"); looked(Today(std::chrono::hours(23))); due("23 h"); looked(Today(std::chrono::hours(25))); due("25 h"); looked(Today(std::chrono::hours(-25))); due("tomorrow");
        day.net.list = "1.2"; day.Run("newest", "", "look"); due("out, not loaded"); day.Run("newest"); due("it came"); CHECK_EQ(t, std::string("never yes, no network yes, just now no, 23 h no, 25 h yes, tomorrow yes, out, not loaded yes, it came no"));
    }
    // a part a new list names and this PC lacks: loaded beside the film, in when nobody holds its folder, once; another part of its maker's package is here and stays as it is
    Home lack("lack"); lack.two = true; lack.Run("run", "vapoursynth-python"); std::ofstream(lack.root / "vapoursynth/python.exe") << "its mark"; lack.net.list = "1.0"; lack.disk.held = true;
    const auto missing = [&](const char* label, const std::string& flag, const std::string& want) {
        const int gets0 = lack.net.gets, ran0 = lack.test.ran; const std::string t = lack.Is(lack.Run("newest", "", flag)); const State s = Load(lack.root); const auto r = s.find("artcnn");
        const std::string is = t + ", " + (r == s.end() ? "none" : Word(r->second)) + (r != s.end() && r->second.trying ? " trying" : "") + " " + std::to_string(NewestOf(s).waiting.size()) + " " + std::to_string(lack.net.gets - gets0) + " " + std::to_string(lack.test.ran - ran0);
        CHECK_EQ(std::string(label) + ": " + is, std::string(label) + ": " + want); if (is != want) for (const std::string& l : lack.said) printf("    %s\n", l.c_str()); };   // what waits, what was loaded, what was tested
    missing("nobody says which card", "", "0  b-1.0.dll, none 0 0 0");
    missing("a film plays: loaded", "list", "2  b-1.0.dll, none 1 1 0");
    missing("the film goes on", "list", "2  b-1.0.dll, none 1 0 0"); lack.disk.held = false;
    lack.disk.plays = true; missing("another film plays, its folder is free", "put", "2  b-1.0.dll, none 1 0 0"); lack.disk.plays = false;
    missing("nobody holds it", "put", "0 a-1.0.dll b-1.0.dll, installed trying 0 0 0");
    missing("once", "list", "0 a-1.0.dll b-1.0.dll, installed trying 0 0 0"); { std::error_code e; CHECK(fs::is_empty(lack.root / kNewFolder, e)); }
    { Args a; a.command = "run"; a.op = "uninstall"; a.id = "artcnn"; a.root = lack.root; a.os = "windows"; CHECK_EQ(Command(a, { lack.disk, lack.net, nullptr, [](const fs::path&) { return std::make_shared<int>(); }, [&](const fs::path&, std::string& t) { t = lack.Pins(); return true; }, [](const std::string&) {} }), 0); }
    missing("the user removed it: it stays away", "list", "0  b-1.0.dll, removed 0 0 0");

    // a test that gave no answer: the version that works stays and nothing is said against the other; the next check tries it, not every player that closes
    Home quiet("quiet"); const auto asks = [&](const char* label, const std::string& flag, const std::string& want, int ran, int got) {
        const int had = quiet.test.ran, gets0 = quiet.net.gets; const std::string t = quiet.Is(quiet.Run("newest", "", flag)); const Record r = Load(quiet.root).at("artcnn");
        CHECK_EQ(std::string(label) + ": " + t + (r.trying ? " trying" : "") + (r.passed.date.empty() ? "" : " passed") + (r.refused.empty() ? "" : " refused") + " " + std::to_string(quiet.test.ran - had) + " " + std::to_string(quiet.net.gets - gets0), std::string(label) + ": " + want + " " + std::to_string(ran) + " " + std::to_string(got)); };
    quiet.net.list = "1.1"; quiet.Run("run", "artcnn"); quiet.test.said = update::Said::Silent;
    asks("the test says nothing: back, no blame", "", "2 a-1.0.dll 1.1 later trying", 1, 1);   // on trial as before: nobody has run 1.0 here either
    asks("a player closed: it rests", "put", "0 a-1.0.dll 1.1 later trying", 0, 0);
    asks("the next check tries it, from what is here", "", "2 a-1.0.dll 1.1 later trying", 1, 0); quiet.test.said = update::Said::Runs;
    asks("and it runs", "", "0 a-1.1.dll passed", 1, 0);
    quiet.net.list = "1.2"; quiet.test.said = update::Said::Untried;
    asks("nothing could be tried: in, on trial", "", "0 a-1.2.dll trying", 1, 1);

    Home v("vendor"); v.trust = "vendor"; v.net.list = "1.1"; v.Run("run", "artcnn");
    for (const auto& [sign, want] : { std::pair{ discover::Sign::None, "0 a-1.0.dll 1.1 waits" }, { discover::Sign::Unknown, "0 a-1.0.dll 1.1 waits" }, { discover::Sign::Valid, "0 a-1.1.dll" } }) { v.net.sign = sign; CHECK_EQ("signature: " + v.Is(v.Run("newest")), std::string("signature: ") + want); }

    Home two("two"); two.two = true; two.net.list = "1.1"; two.Run("run", "artcnn"); two.Run("run", "vapoursynth-python"); std::ofstream(two.root / "vapoursynth/python.exe") << "its mark"; two.test.bad = "b-1.1.dll";
    const auto both = [&](const char* label, const std::string& want) { const std::string t = two.Is(two.Run("newest")); CHECK_EQ(std::string(label) + ": " + t, std::string(label) + ": " + want); if (t != want) for (const std::string& l : two.said) printf("    %s\n", l.c_str()); };
    both("one release, two parts, one bad", "1 a-1.0.dll b-1.0.dll 1.1 failed");
    two.net.list = "1.2"; both("both move", "0 a-1.2.dll b-1.2.dll");
    { const State s = Load(two.root); CHECK_MSG(!s.at("artcnn").trying && s.at("vapoursynth-python").trying && s.at("vapoursynth-python").passed.date.empty(), "the part that no test opened is %s trial", s.at("vapoursynth-python").trying ? "on" : "not on"); }

    // a method of the core's own answers wrongly with the new file: it goes back before any film, and one that answers rightly has passed
    Home own1("own-method"); own1.net.list = "1.0"; own1.test.black = "a-1.2.dll"; own1.Run("run", "artcnn"); own1.net.list = "1.1"; own1.Run("newest");
    { const Record r = Load(own1.root).at("artcnn"); CHECK_MSG(r.version == "1.1" && !r.trying && RanOn(r.passed, { r.passed.core, r.passed.driver, "" }, "core/anime.artcnn"), "1.1 %s, on %zu cards", r.trying ? "on trial" : "passed", r.passed.methods.size()); }
    own1.net.list = "1.2"; CHECK_EQ("a core method that answers wrongly: " + own1.Is(own1.Run("newest")), std::string("a core method that answers wrongly: 1 a-1.1.dll 1.2 failed"));
    // the graphics device goes away in the trial of a new file: the old one comes back, the new one is not refused and is tried again
    own1.net.list = "1.3"; own1.test.reset = "a-1.3.dll"; CHECK_EQ("a lost device in the trial: " + own1.Is(own1.Run("newest")), std::string("a lost device in the trial: 2 a-1.1.dll 1.3 later"));
    own1.test.reset = ""; CHECK_EQ("the next check: " + own1.Is(own1.Run("newest")), std::string("the next check: 0 a-1.3.dll"));
    // two versions in a row end the self-test; with the old file it ran before each: the core's method is not refused for it
    { State s = Load(own1.root); Record& r = s["core"]; r.Set(Status::Installed, By::Auto, ""); r.version = "1.0"; r.files = { { "core/pushcore.dll", 1, "CC", {} } }; Save(own1.root, s); }
    for (const char* v : { "1.4", "1.5" }) { own1.net.list = v; own1.test.crash = std::string("a-") + v + ".dll"; own1.test.trials = {}; CHECK_EQ("the trial crashes: " + own1.Is(own1.Run("newest")), std::string("the trial crashes: 1 a-1.3.dll ") + v + " failed"); }
    own1.Run("newest", "", "put");
    { const State s = Load(own1.root); const Record& r = s.at("core"); CHECK_MSG(own1.test.runs >= 4 && r.refused.empty() && r.lost.size() == 1, "after two crashed trials: %zu refused, %zu lost", r.refused.size(), r.lost.size()); }
    // a method that answers wrongly with the file before and with the new one too: the new one goes in, the method is refused; and what is known of a file comes back with it
    const auto then = [&](const char* v) { own1.test.trials = {}; own1.net.list = v; std::string t = own1.Is(own1.Run("newest")) + " refused:"; const State s = Load(own1.root); for (const Refusal& y : s.at("core").refused) t += " " + y.method + " " + y.why; return t; };
    own1.test.crash.clear(); own1.test.black = "*"; CHECK_EQ(then("1.6"), std::string("0 a-1.6.dll refused: anime.artcnn its picture is black"));
    own1.test.crash = "a-1.7.dll"; CHECK_EQ(then("1.7"), std::string("2 a-1.6.dll 1.7 later refused: anime.artcnn its picture is black"));
    own1.test.crash.clear(); own1.test.black = "-"; CHECK_EQ(then("1.8"), std::string("0 a-1.8.dll refused:"));   // the word stood until the test said another one of the new file
    // two cards: a version that breaks a method on the second one alone goes back, is refused for that card and is not offered again; a word on one card is that card's alone
    { Home pc("two-cards"); pc.cards = { "fast", "small" }; pc.test.trials.cards = pc.cards; pc.net.list = "1.0"; pc.test.black = "a-1.1.dll"; pc.test.on = "small"; pc.Run("run", "artcnn"); pc.net.list = "1.1";
      const std::string first = pc.Is(pc.Run("newest")); const State s = Load(pc.root); std::string on; for (const Refusal& y : s.at("artcnn").refused) on += y.version + " " + y.card;
      const int had = pc.test.ran; pc.Run("newest"); CHECK_EQ(first + " | " + on + " | " + std::to_string(pc.test.ran - had), std::string("1 a-1.0.dll 1.1 failed | 1.1 small | 0")); }
    { update::Trials none; CHECK_MSG(update::Stays(none.After({}, nullptr)), "with no method named nobody would say no"); }

    // a film's own word, from its note to the files: the version that worked comes back and may run again, all of its package with it, and the one that failed is not offered again
    Home film("film"); film.two = true; film.net.list = "1.0"; film.Run("run", "artcnn"); film.Run("run", "vapoursynth-python"); std::ofstream(film.root / "vapoursynth/python.exe") << "its mark"; film.test.said = update::Said::Untried;
    { State s = Load(film.root); Record& core = s["core"]; core.Set(Status::Installed, By::Auto, ""); core.version = "1.0"; core.files = { { "core/pushcore.dll", 1, "AA", {} } }; CHECK(Save(film.root, s)); }
    const auto plays = [&](const char* process, const char* state, const std::string& flag, const std::string& want) {
        CHECK(WriteNote(film.root, { "core", process, state, "anime.artcnn", FilesId(Load(film.root).at("core")), "1.0", "32.1", std::string("2026-12-16T00:00:0") + process + "Z", "", "" }));
        const int rc = film.Run("newest", "", flag); const State s = Load(film.root); const Record& r = s.at("artcnn"); const std::string t = film.Is(rc) + (r.trying ? " trying" : "") + (s.at("core").refused.empty() ? "" : " barred");
        CHECK_EQ(std::string("film ") + process + ": " + t, std::string("film ") + process + ": " + want); };
    plays("1", kPassed, "", "0 a-1.0.dll b-1.0.dll"); film.net.list = "1.1";
    CHECK_EQ("a newer one: " + film.Is(film.Run("newest")), std::string("a newer one: 0 a-1.1.dll b-1.1.dll"));
    plays("2", kStarted, "put", "0 a-1.1.dll b-1.1.dll trying");
    plays("3", kStarted, "put", "0 a-1.0.dll b-1.0.dll 1.1 failed");
    plays("4", kPassed, "", "0 a-1.0.dll b-1.0.dll 1.1 failed");

    // a part with a number of its own in a larger package: nobody says it of a newer package, and a later list still moves it
    Home num("number"); num.two = true; num.number = "3.1"; num.net.list = "1.1"; num.Run("run", "artcnn"); num.Run("run", "vapoursynth-python"); std::ofstream(num.root / "vapoursynth/python.exe") << "its mark";
    const auto number = [&](const char* label, const std::string& flag, const std::string& want) {
        const std::string t = num.Is(num.Run("newest", "", flag)); const State s = Load(num.root); const auto f = NewestOf(s).found; const auto x = f.find("vapoursynth-python");
        CHECK_EQ(std::string(label) + ": " + t + ", b is '" + s.at("vapoursynth-python").version + "'" + (x == f.end() ? "" : " told '" + x->second.version + "'"), std::string(label) + ": " + want); };
    number("looked: its number is not the package's", "look", "0 a-1.0.dll b-1.0.dll 1.1 click, b is '3.1' told ''");
    number("taken: not known", "", "0 a-1.1.dll b-1.1.dll, b is ''");
    number("nothing newer: it stays", "", "0 a-1.1.dll b-1.1.dll, b is ''"); num.pinned = "1.2"; num.number = "3.2";
    number("a later list moves it", "", "0 a-1.2.dll b-1.2.dll, b is '3.2'");

    // a range belongs to the package that moves together: the part without one waits with the part that has one, also where that one is not here
    two.range.clear(); two.net.list = "9.5"; both("one range for the package", "0 a-1.2.dll b-1.2.dll 9.5 waits");
    Home own("own"); own.range.clear(); own.two = true; own.net.list = "9.5"; own.Run("run", "artcnn");
    CHECK_EQ("the part with the range is not here: " + own.Is(own.Run("newest")), std::string("the part with the range is not here: 0 a-1.0.dll  9.5 waits"));
    own.two = false; CHECK_EQ("no range and a page of its own: " + own.Is(own.Run("newest")), std::string("no range and a page of its own: 0 a-9.5.dll"));

    // A file the core knows by its bytes stays while the rest of its part follows the maker; the version is the maker's then, the bytes are not. Core and list move
    // on together later: the file has to come, though the number says nothing is new. h: what the last row fetched
    Home mix("mixed"); mix.pair = true; mix.Run("run", "artcnn"); mix.Core("1.0"); mix.net.list = "1.1"; int had = mix.net.gets;
    const auto set = [&](Home& h, const char* label, int rc, const std::string& want, int got) { const std::string t = h.Is(rc) + ", " + std::to_string(h.net.gets - had); had = h.net.gets;
        CHECK_EQ(std::string(label) + ": " + t, std::string(label) + ": " + want + ", " + std::to_string(got)); if (t != want + ", " + std::to_string(got)) for (const std::string& l : h.said) printf("    %s\n", l.c_str()); };
    set(mix, "the known file stays, the rest follows", mix.Run("newest"), "0 a-1.1.dll b-1.0.dll", 1);
    set(mix, "and rests", mix.Run("newest"), "0 a-1.1.dll b-1.0.dll", 0);
    mix.pinned = "1.1"; set(mix, "the list moves, the core still waits: its file stays", mix.Run("newest"), "0 a-1.1.dll b-1.0.dll", 0);
    fs::remove(mix.root / "pmml/graphs/anime-sr/a.dll"); set(mix, "Repair goes by the same rule", mix.Run("run", "artcnn"), "0 a-1.1.dll b-1.0.dll", 1);
    mix.Core("1.1"); mix.net.down = true; set(mix, "the core moves, no network: all stays as it is", mix.Run("newest"), "0 a-1.1.dll b-1.0.dll 1.1 click", 0);
    mix.net.down = false; set(mix, "the network is back: the file comes, that one alone", mix.Run("newest"), "0 a-1.1.dll b-1.1.dll", 1); CHECK(NewestOf(Load(mix.root)).taken.empty());
    set(mix, "once", mix.Run("newest"), "0 a-1.1.dll b-1.1.dll", 0);
    mix.net.list = "1.2"; set(mix, "a later version of the maker's: the same again", mix.Run("newest"), "0 a-1.2.dll b-1.1.dll", 1);
    mix.pinned = "1.2"; mix.Core("1.2", "1.1"); fs::remove(mix.root / "pmml/graphs/anime-sr/b.dll"); set(mix, "a core that takes both: Repair brings the list's", mix.Run("run", "artcnn"), "0 a-1.2.dll b-1.2.dll", 1);
    {   // what the user said counts before the bytes: a part that is kept, and the tested set
        Home kept("kept"); kept.pair = true; kept.Run("run", "artcnn"); kept.Core("1.0"); kept.net.list = "1.1"; kept.Run("newest"); kept.Run("keep", "artcnn"); kept.pinned = "1.1"; kept.Core("1.1"); had = kept.net.gets;
        set(kept, "a part that is kept", kept.Run("newest"), "0 a-1.1.dll b-1.0.dll", 0);
        Home back("tested"); back.pair = true; back.Run("run", "artcnn"); back.Core("1.0"); back.net.list = "1.1"; back.Run("newest"); had = back.net.gets;
        set(back, "back to the tested set", back.Run("tested"), "0 a-1.0.dll b-1.0.dll", 0);
        set(back, "it stays there", back.Run("newest"), "0 a-1.0.dll b-1.0.dll", 0);
        back.pinned = "1.1"; back.Core("1.1"); back.net.list = "1.1 1.2"; set(back, "a new list has a tested set of its own, and no more", back.Run("newest"), "0 a-1.1.dll b-1.1.dll", 1);   // the other one lies in the way back
    }

    // Every ending of a trial, for a version of the maker's and for the list's own newer row: a package of two parts that ran, and its next version. What lies there, what is said
    // of it, what the records say ("not its files": they name others than those that lie there; open: a way back is still to go), then the tests and the downloads of that run
    const auto look = [](Home& h, int rc) {
        const State s = Load(h.root); std::error_code e; std::string t = h.Is(rc) + ";";
        for (const char* id : { "artcnn", "vapoursynth-python" }) if (const Record* r = Find(s, id)) {
            t += " " + r->version + (r->moving ? " moving" : "") + (std::any_of(r->refused.begin(), r->refused.end(), [&](const Refusal& q) { return q.driver == h.driver; }) ? " refused" : "") + (r->status == Status::Installed ? "" : " " + Word(*r));
            for (const File& f : r->files) if (!SameText(h.disk.Hash(h.root / f.path), f.sha256)) t += " not its files";
        }
        return t + (fs::exists(h.root / pm::install_root::kMovingJsonA, e) ? "; open" : ""); };
    const auto start = [&](Home& h, bool list, bool moves = true) {   // both parts at 1.0, and they ran in a player; then 1.1 is out
        h.two = true; h.net.list = "1.0"; h.Run("run", "artcnn"); h.Run("run", "vapoursynth-python"); std::ofstream(h.root / "vapoursynth/python.exe") << "its mark";
        State s = Load(h.root); for (const char* id : { "artcnn", "vapoursynth-python" }) { Pass(s.at(id).passed, { "1.0", "32.1", "" }, "2026-12-16T00:00:00Z", { "core/anime.artcnn" }); s.at(id).trying = false; } CHECK(Save(h.root, s));
        if (list) { fs::create_directories(h.root / "previous/lists"); std::ofstream(h.root / "previous/lists/pins.json", std::ios::binary) << h.Pins(); }   // where an update of the list leaves the one before
        if (moves) (list ? h.pinned : h.net.list) = "1.1"; };
    const auto player = [&](Home& h) { State s = Load(h.root); Record& r = s.at("artcnn"); r.refused.push_back({ FilesId(r), r.version, "1.0", h.driver, "", "a film stopped", "7", "" }); CHECK(Save(h.root, s)); };   // it says that what is here failed
    for (const bool list : { false, true }) {
        const std::string who = list ? "the list's, " : "the maker's, ";
        const auto see = [&](Home& h, const std::string& label, const std::string& flag, const std::string& want) {   // flag: auto = the repair of both that the run for a new list does right after
            const int ran = h.test.ran, gets0 = h.net.gets; const int rc = flag == "auto" ? (std::max)(h.Run("run", "artcnn", flag), h.Run("run", "vapoursynth-python", flag)) : h.Run("newest", "", flag);
            const std::string t = look(h, rc) + " " + std::to_string(h.test.ran - ran) + " " + std::to_string(h.net.gets - gets0);
            CHECK_EQ(who + label + ": " + t, who + label + ": " + want); if (t != want) for (const std::string& l : h.said) printf("    %s\n", l.c_str()); };
        const std::string v10 = "a-1.0.dll b-1.0.dll", v11 = "a-1.1.dll b-1.1.dll";
        {   Home h("end-pass"); start(h, list); int copies = -1; h.test.during = [&] { copies = int(update::FilesBelow(h.root / kNewFolder).size() + update::FilesBelow(h.root / kTemp).size()); };   // what lies there twice while it is tried
            see(h, "it passes", "", "0 " + v11 + "; 1.1 1.1 1 2"); see(h, "and is what a repair brings", "auto", "0 " + v11 + "; 1.1 1.1 0 0");
            CHECK_EQ(who + "second copies of the new files during the test: " + std::to_string(copies), who + "second copies of the new files during the test: 0");
            player(h); see(h, "then it fails in a player: the one before", "put", "0 " + v10 + " 1.1 failed; 1.0 refused 1.0 0 0"); see(h, "which a repair keeps", "auto", "0 " + v10 + " 1.1 failed; 1.0 refused 1.0 0 0");
            see(h, "and the next check", "", "0 " + v10 + " 1.1 failed; 1.0 refused 1.0 0 0"); }
        {   Home h("end-fail"); start(h, list); h.test.bad = "b-1.1.dll";
            see(h, "one of two parts fails: both go back", "", "1 " + v10 + " 1.1 failed; 1.0 refused 1.0 refused 1 2"); see(h, "a repair does not bring it", "auto", "0 " + v10 + " 1.1 failed; 1.0 refused 1.0 refused 0 0");
            see(h, "the next check says it again", "", "0 " + v10 + " 1.1 failed; 1.0 refused 1.0 refused 0 0"); fs::remove(h.root / "pmml/graphs/anime-sr/a.dll");
            see(h, "a lost file of the one that stays", "auto", "0 " + v10 + " 1.1 failed; 1.0 refused 1.0 refused 0 1"); h.test.bad.clear(); h.driver = "32.2";
            see(h, "another driver: tried again", "", "0 " + v11 + "; 1.1 1.1 1 2"); }
        {   Home h("end-lost"); start(h, list); h.test.bad = "b-1.1.dll"; h.Run("newest"); fs::remove(h.root / "pmml/graphs/anime-sr/a.dll"); h.net.down = true;   // a file of the one that stays is lost, and there is no network: the part needs repair, the verdict stands
            see(h, "no network for a lost file", "auto", "1  b-1.0.dll 1.1 failed; 1.0 refused failed not its files 1.0 refused 0 0"); h.net.down = false;
            see(h, "the network is back: the old one, not the one that failed", "auto", "0 " + v10 + " 1.1 failed; 1.0 refused 1.0 refused 0 1"); }
        {   Home h("end-next"); start(h, list); h.test.bad = "b-1.1.dll"; h.Run("newest"); (list ? h.pinned : h.net.list) = "1.2";
            see(h, "another version: tried", "", "0 a-1.2.dll b-1.2.dll; 1.2 refused 1.2 refused 1 2"); }
        {   Home h("end-silent"); start(h, list); h.test.said = update::Said::Silent;
            see(h, "no answer", "", "2 " + v10 + " 1.1 later; 1.0 1.0 1 2"); see(h, "a repair does not bring it", "auto", "0 " + v10 + " 1.1 later; 1.0 1.0 0 0"); see(h, "a player closed: it rests", "put", "0 " + v10 + " 1.1 later; 1.0 1.0 0 0");
            h.test.said = update::Said::Runs; see(h, "the next check tries it", "", "0 " + v11 + "; 1.1 1.1 1 0"); }
        if (list) {   // also where its maker has no page, or it is down: a check is a run that looks for new files, whatever answers
            Home h("end-nopage"); start(h, list); h.net.status = 500; h.test.during = [] { throw Off{}; }; h.Run("newest"); h.test.during = nullptr;
            see(h, "the PC went off, and no page", "put", "0 " + v10 + " 1.1 later; 1.0 1.0 0 0"); see(h, "the next check tries it without a page", "", "0 " + v11 + "; 1.1 1.1 1 0"); }
        {   Home h("end-film"); start(h, list); h.disk.held = true;
            see(h, "a film plays", "", "2 " + v10 + " 1.1 ready; 1.0 1.0 0 2"); h.disk.held = false; see(h, "a repair does not bring it untried", "auto", "0 " + v10 + " 1.1 ready; 1.0 1.0 0 0"); see(h, "the film is over", "put", "0 " + v11 + "; 1.1 1.1 1 0"); }
        {   Home h("end-plays"); start(h, list); h.disk.plays = true;   // a player that has read the part's files and closed them: no trial and no exchange beside it. The way back waits for those that have its own files open alone: it is marked, so no player loads it
            see(h, "a player runs that holds no file of the part", "", "2 " + v10 + " 1.1 ready; 1.0 1.0 0 2"); const auto told = NewestOf(Load(h.root)).found; CHECK_EQ(told.count("artcnn") ? told.at("artcnn").why : "", std::string("in use by player (pid 7)"));
            h.disk.plays = false; h.test.bad = "b-1.1.dll"; h.test.during = [&] { h.disk.plays = true; };
            see(h, "one opens in the test, and it fails", "put", "1 " + v10 + " 1.1 failed; 1.0 refused 1.0 refused 1 0"); }
        {   // two packages wait, and one question about every program serves the run; a video's record answers alone. No part is marked while every program is looked at
            Home h("asks"); start(h, list); h.extra = true; h.disk.film = true; int marked = 0; h.disk.walked = [&] { for (const auto& [id, r] : Load(h.root)) marked += r.moving; };
            const auto walks = [&](const std::string& label, const std::string& flag, const std::string& want, int n) { const int had = h.disk.walks; see(h, label, flag, want); CHECK_EQ(who + label + ", looks at every program: " + std::to_string(h.disk.walks - had), who + label + ", looks at every program: " + std::to_string(n)); };
            walks("two wait, a video plays", "list", "2 " + v10 + " 1.1 ready; 1.0 1.0 0 3", 0); h.disk.film = false; h.disk.plays = true;
            walks("two wait, a player is open", "put", "2 " + v10 + " 1.1 ready; 1.0 1.0 0 0", 1); h.disk.plays = false;
            walks("two wait, nobody plays", "put", "0 " + v11 + "; 1.1 1.1 1 0", 3); CHECK_MSG(fs::exists(h.root / "pmml/content-model/c.dll") && !marked, "%sboth are in, %d parts were marked while every program was looked at", who.c_str(), marked); }
        {   Home h("end-opens"); start(h, list); h.test.bad = "b-1.1.dll"; h.test.during = [&] { h.disk.held = true; };
            see(h, "a player opens in the test, and it fails", "", "1 " + v11 + " 1.1 failed; 1.1 moving refused 1.1 moving refused; open 1 2"); see(h, "the player is still open", "put", "2 " + v11 + " 1.1 failed; 1.1 moving refused 1.1 moving refused; open 0 0");
            h.disk.held = false; see(h, "it closed: the one before is back", "put", "0 " + v10 + " 1.1 failed; 1.0 refused 1.0 refused 0 0"); }
        {   Home h("end-opens2"); start(h, list); h.test.said = update::Said::Silent; h.test.during = [&] { h.disk.held = true; };
            see(h, "a player opens in the test, no answer", "", "2 " + v11 + " 1.1 later; 1.1 moving 1.1 moving; open 1 2"); h.disk.held = false; h.test.during = nullptr; h.test.said = update::Said::Runs;
            see(h, "it closed: the one before is back, and it rests", "put", "0 " + v10 + " 1.1 later; 1.0 1.0 0 0"); see(h, "the next check tries it again", "", "0 " + v11 + "; 1.1 1.1 1 0"); }
        {   Home h("end-off"); start(h, list); h.test.during = [] { throw Off{}; };
            see(h, "the PC goes off in the test", "", "99 " + v11 + " 1.1 ready; 1.1 1.1; open 1 2"); see(h, "it is on again: the one before is back", "put", "0 " + v10 + " 1.1 later; 1.0 1.0 0 0"); see(h, "a repair", "auto", "0 " + v10 + " 1.1 later; 1.0 1.0 0 0");
            see(h, "off again at the next check", "", "99 " + v11 + " 1.1 ready; 1.1 1.1; open 1 0"); see(h, "twice in a row is an answer", "put", "1 " + v10 + " 1.1 unfinished; 1.0 refused 1.0 refused 0 0"); see(h, "and no third time", "", "0 " + v10 + " 1.1 unfinished; 1.0 refused 1.0 refused 0 0");
            h.test.during = nullptr; const int had62 = h.test.ran; const std::string t = look(h, h.Run("newest", "vapoursynth-python", "take")); CHECK_EQ(who + "one press on one part tries the whole package: " + t + " " + std::to_string(h.test.ran - had62), who + "one press on one part tries the whole package: 0 " + v11 + "; 1.1 1.1 1"); }
        {   // a test that takes too long: no verdict, more time on another evening, and the second one like that is an answer. Another try in the same evening counts nothing
            const auto evening = [&](Home& h) { State s = Load(h.root); Newest n = NewestOf(s); for (auto& [id, c] : n.cut) c.from -= 26 * 3600, c.last -= 26 * 3600, c.day = "2000-01-01"; Put(s, n); Save(h.root, s); };   // it goes by
            Home h("end-clock"); start(h, list); h.test.said = update::Said::Silent; h.test.cut = true; int before = -1; h.test.during = [&] { before = h.test.before; }; const auto told = [&](const char* label, int want) { CHECK_EQ(who + label + ": " + std::to_string(before), who + label + ": " + std::to_string(want)); };
            see(h, "a clock ends the test", "", "2 " + v10 + " 1.1 later; 1.0 1.0 1 2"); told("the first time", 0); see(h, "it rests until the next check", "put", "0 " + v10 + " 1.1 later; 1.0 1.0 0 0");
            see(h, "asked again the same evening", "", "2 " + v10 + " 1.1 later; 1.0 1.0 1 0"); told("the same evening", 0); see(h, "and once more", "", "2 " + v10 + " 1.1 later; 1.0 1.0 1 0"); told("the same evening still", 0);
            evening(h); see(h, "on another evening it is an answer", "", "1 " + v10 + " 1.1 unfinished; 1.0 refused 1.0 refused 1 0"); told("another evening", 1); see(h, "and no third time", "", "0 " + v10 + " 1.1 unfinished; 1.0 refused 1.0 refused 0 0"); }
        {   Home h("card"); start(h, list); h.test.card = update::kSayTaken;   // another program uses the graphics card: nothing moves, it waits as beside a player; taken in the middle: back, and nothing is said of it
            see(h, "the card is taken", "", "2 " + v10 + " 1.1 ready; 1.0 1.0 0 2"); see(h, "still", "put", "2 " + v10 + " 1.1 ready; 1.0 1.0 0 0"); h.test.card.clear();
            h.test.said = update::Said::Silent; h.test.during = [&] { h.test.card = update::kSayTaken; }; see(h, "free, then taken", "put", "2 " + v10 + " 1.1 ready; 1.0 1.0 1 0"); CHECK_MSG(NewestOf(Load(h.root)).cut.empty(), "%sno evening is counted", who.c_str());
            h.test.card.clear(); h.test.during = {}; h.test.said = update::Said::Runs; see(h, "free: in, without a request", "put", "0 " + v11 + "; 1.1 1.1 1 0"); const int asked = h.test.asked; see(h, "nothing waits", "put", "0 " + v11 + "; 1.1 1.1 0 0"); CHECK(h.test.asked == asked); }
        {   Home h("end-clock2"); start(h, list); h.test.said = update::Said::Silent; h.test.cut = true; h.Run("newest"); const size_t cut = NewestOf(Load(h.root)).cut.size(); h.test.said = update::Said::Runs; h.test.cut = false;
            see(h, "slow once, then through", "", "0 " + v11 + "; 1.1 1.1 1 0"); CHECK_MSG(cut == 2 && NewestOf(Load(h.root)).cut.empty(), "%d parts with an evening, and %d once they are through", int(cut), int(NewestOf(Load(h.root)).cut.size())); }
        {   // the list says no version of these parts: the bytes say that they are others
            Home h("end-nameless"); h.nameless = true; start(h, list); h.test.bad = "b-1.1.dll"; const std::string none = list ? "" : "1.1";
            if (list) { h.Run("list"); JValue l; std::string err; for (const std::string& x : h.said) JsonParse(x, l, err); for (const JValue& x : l.get("rows")->a) if (x.str("id") == "artcnn") CHECK_EQ("the page of a part without a version: " + x.str("state") + (x.boolean("rest") ? " rest" : ""), std::string("the page of a part without a version: update")); }
            const auto shows = [&](const std::string& what, const std::string& t) { const bool in = t.find(what) != t.npos; CHECK_MSG(in, "%sno version, %s: %s", who.c_str(), what.c_str(), t.c_str()); };
            shows("1 " + v10 + " ", look(h, h.Run("newest"))); h.Run("run", "artcnn", "auto"); h.Run("run", "vapoursynth-python", "auto"); shows("0 " + v10 + " ", look(h, h.Run("newest"))); CHECK_MSG(h.test.ran == 1, "%stried %d times", who.c_str(), h.test.ran);
            h.test.bad.clear(); h.driver = "32.2"; shows("0 " + v11, look(h, h.Run("newest"))); h.Run("run", "artcnn", "auto"); shows("0 " + v11, look(h, 0)); }
        {   // a version nobody could try, then one that fails: both parts are on trial again as before, and their way back is the one that ran, also where the PC goes off on the way
            std::string bad; for (int at = -1; at >= -1; at++) { Home h(("again" + std::to_string(at)).c_str()); start(h, list); h.test.said = update::Said::Untried; h.Run("newest"); (list ? h.pinned : h.net.list) = "1.2"; h.test.said = update::Said::Runs; h.test.bad = "b-1.2.dll";
                h.disk.left = at; const int rc = h.Run("newest"); h.disk.left = -1; if (rc == kOff) h.Run("newest", "", "put"); const State s = Load(h.root); std::string is;
                for (const char* id : { "artcnn", "vapoursynth-python" }) { const Record& r = s.at(id); is += r.version + (r.trying ? " on trial" : "") + (r.was ? ", back " + r.was->version : "") + "; "; }
                if (is != "1.1 on trial, back 1.0; 1.1 on trial, back 1.0; ") bad += "\n" + std::to_string(at) + ": " + is;
                if (at >= 0 && rc != kOff) break; }
            CHECK_EQ(who + "a version on trial comes back on trial:" + bad, who + "a version on trial comes back on trial:"); }
        {   // a person keeps one part of the package: it stays as it is, the other one is tried and goes in, and comes back alone where it fails
            Home h("kept-one"); start(h, list); h.Run("keep", "vapoursynth-python"); const std::string mix = "a-1.1.dll b-1.0.dll";
            see(h, "one part is kept: the other goes in, tried", "", "0 " + mix + "; 1.1 1.0 1 1"); see(h, "a repair keeps both", "auto", "0 " + mix + "; 1.1 1.0 0 0");
            (list ? h.pinned : h.net.list) = "1.2"; h.test.bad = "a-1.2.dll"; see(h, "the next one fails: that one alone goes back", "", "1 " + mix + " 1.2 failed; 1.1 refused 1.0 1 1");
            h.Run("keep", "vapoursynth-python", "off"); h.test.bad.clear(); h.driver = "32.2"; see(h, "not kept any more: both follow", "", "0 a-1.2.dll b-1.2.dll; 1.2 1.2 1 2"); }
        {   // and where both wait already, the one that is kept waits no more
            Home h("kept-late"); start(h, list); h.disk.held = true; h.Run("newest"); h.disk.held = false; h.Run("keep", "vapoursynth-python"); see(h, "kept while both waited", "put", "0 a-1.1.dll b-1.0.dll; 1.1 1.0 1 0"); }
        {   // the version that waits for a player to close is taken back: by the list that named it, or it stops films, or the list lets it in no more
            for (const char* how : { "gone", "blocked", "range" }) { Home h((std::string("withdrawn-") + how).c_str()); start(h, list); h.disk.held = true; h.Run("newest"); h.disk.held = false;
                if (*how == 'g') h.pinned = "1.0"; else if (*how == 'b') h.blocked = "a-1.1.dll"; else h.range = ">=1 <1.1";
                const bool in = *how == 'g' ? !list : *how == 'r' && list;   // the maker still offers it; the list's own row needs no range
                see(h, std::string("withdrawn (") + how + ")", "put", in ? "0 " + v11 + "; 1.1 1.1 1 0" : "0 " + v10 + "; 1.0 1.0 0 0"); } }
        {   // the way back of one package waits for a player that opened in its test: the next package of that run begins nothing, and all of the first one's comes back
            Home h("two-open"); start(h, list); h.test.bad = "b-1.1.dll"; h.extra = true; h.test.during = [&] { h.disk.heldIn = "vapoursynth"; };
            see(h, "a second package beside an open trial", "list", "1 " + v11 + " 1.1 failed; 1.1 moving refused 1.1 moving refused; open 1 3"); CHECK_MSG(!fs::exists(h.root / "pmml/content-model/c.dll"), "%sthe second package went in beside it", who.c_str());
            if (list) { const int rc = h.Run("run", "content-model"); CHECK_EQ("a person sets up another part beside it: " + std::to_string(rc) + (fs::exists(h.root / "pmml/content-model/c.dll") ? " there" : ""), std::string("a person sets up another part beside it: 0 there")); CHECK_EQ("the one that waits is refused: " + std::to_string(h.Run("run", "artcnn")), std::string("the one that waits is refused: 2")); }
            const auto second = [&] { const State s = Load(h.root); const auto r = s.find("content-model"); return r == s.end() ? std::string("none") : RecordText(r->second); }; const std::string beside = second();
            h.disk.heldIn.clear(); h.test.during = nullptr; see(h, "it closed: the first one's files and records, then the second package", "put", "0 " + v10 + " 1.1 failed; 1.0 refused 1.0 refused 0 0"); CHECK_MSG(fs::exists(h.root / "pmml/content-model/c.dll"), "%sthe second package came later", who.c_str()); if (list) CHECK_EQ(second(), beside); }   // the first one's way back touched none of what was set up beside it
        {   // the version before the one that stayed is still a way back after the next one failed
            Home h("end-chain"); start(h, list); h.Run("newest"); (list ? h.pinned : h.net.list) = "1.2"; h.test.bad = "b-1.2.dll"; h.Run("newest"); player(h);
            see(h, "1.2 failed, then 1.1 fails in a player: 1.0, from this PC", "put", "0 " + v10 + " 1.1 failed; 1.0 refused 1.0 refused 0 0"); }
        {   // it goes off in the middle of a write of the records themselves (components.h Save: the new file, then the backup, then the change of names): half of either lies there
            Home h("end-half"); start(h, list); h.test.during = [&] { const std::string is = Bytes(RecordFile(h.root)); for (const char* end : { ".new", ".bak" }) std::ofstream(RecordFile(h.root, end), std::ios::binary | std::ios::trunc) << is.substr(0, is.size() / 2); throw Off{}; };
            h.Run("newest"); h.test.during = nullptr; see(h, "a record written by half", "put", "0 " + v10 + " 1.1 later; 1.0 1.0 0 0"); see(h, "and the next check", "", "0 " + v11 + "; 1.1 1.1 1 0"); }
        {   // the PC goes off before any one step on the disk, whatever the test would have said: the next run has all of the old files or all of the new ones, and the end is the same
            std::string bad; int cuts = 0;
            for (const bool fails : { false, true }) for (int at = 0; at >= 0; at++) {
                Home h(("cut" + std::to_string(at)).c_str()); start(h, list); if (fails) h.test.bad = "b-1.1.dll"; h.disk.left = at; const int rc = h.Run("newest"); h.disk.left = -1;
                if (rc != kOff) { at = -2; continue; }
                cuts++; const std::string next = look(h, h.Run("newest", "", "put")), at1 = std::to_string(at) + (fails ? " fails" : " passes"); const bool old = next.find(v10) != next.npos, in = next.find(v11) != next.npos;
                if (old == in || (in && fails) || next.find("not its files") != next.npos || next.find("open") != next.npos) bad += "\n" + at1 + ", next: " + next;
                const std::string end = look(h, h.Run("newest")); if (end.find(fails ? v10 + " 1.1 failed; 1.0 refused 1.0 refused" : v11 + "; 1.1 1.1") == end.npos) bad += "\n" + at1 + ", in the end: " + end;
            }
            CHECK_EQ(who + "the PC off at any step:" + bad, who + "the PC off at any step:"); constexpr int kSteps = 20; CHECK_MSG(cuts > kSteps, "only %d steps", cuts); }
        {   // two versions that nobody could try, one after the other: the way back is still the one that ran
            Home h("end-untried"); start(h, list); h.test.said = update::Said::Untried;
            see(h, "nothing could be tried: in", "", "0 " + v11 + "; 1.1 1.1 1 2"); (list ? h.pinned : h.net.list) = "1.2"; see(h, "and the next one", "", "0 a-1.2.dll b-1.2.dll; 1.2 1.2 1 2");
            player(h); see(h, "it fails in a player: the last one that ran", "put", "0 " + v10 + " 1.2 failed; 1.0 refused 1.0 0 0"); }
        {   // too little room: nothing is loaded, what is here stays, and the user reads why
            Home h("end-room"); start(h, list); h.huge = true; see(h, "too little room", "", "0 " + v10 + " 1.1 click; 1.0 1.0 0 0"); see(h, "a repair does not touch it", "auto", "0 " + v10 + " 1.1 click; 1.0 1.0 0 0");
            const auto told = NewestOf(Load(h.root)).found; CHECK_MSG(told.count("artcnn") && told.at("artcnn").why.find("not enough free space") != std::string::npos, "too little room: '%s'", told.count("artcnn") ? told.at("artcnn").why.c_str() : ""); }
        {   // the updater of the release before ends what this one began: it does not know the word for a trial in the journal, so the new files stay, and a player's word still brings the old ones back
            Home h("end-older"); start(h, list); h.test.during = [] { throw Off{}; }; h.Run("newest"); h.test.during = nullptr;
            std::string text = Bytes(h.root / pm::install_root::kMovingJsonA); for (size_t at; (at = text.find("\"way\": \"try\"")) != text.npos;) text.replace(at, std::string("\"way\": \"try\"").size(), "\"way\": \"later\""); std::ofstream(h.root / pm::install_root::kMovingJsonA, std::ios::binary) << text;
            see(h, "an older updater ends it", "put", "0 " + v11 + "; 1.1 1.1 0 0"); CHECK(!Load(h.root).newest.get("trial"));
            player(h); see(h, "and a player's word brings the old ones back", "put", "0 " + v10 + " 1.1 failed; 1.0 refused 1.0 0 0");
            bool there = false; State s; CHECK(StateFrom(ReadText(RecordFile(h.root), there), s) == Reads::Yes && s.oldest == 1); }   // every release from the first one on reads this record
    }
    {   // back to the tested set is no trial. The PC goes off at any step of it, and a file that came by then is damaged: all goes back, and the records say what lies there
        std::string bad; int hurt = 0; const std::string v10 = "a-1.0.dll b-1.0.dll";
        for (int at = 0; at >= 0; at++) { Home h(("tested-cut" + std::to_string(at)).c_str()); start(h, false); h.Run("newest"); h.disk.left = at; const int rc = h.Run("tested"); h.disk.left = -1; if (rc != kOff) break;
            bool now = false;   // (no network, or it would come once more; from the word keep on it stands, and Repair looks after it)
            if (const std::string j = Bytes(h.root / pm::install_root::kMovingJsonA); j.find("\"in\"") != j.npos && j.find("\"keep\"") == j.npos) for (const char* f : { "pmml/graphs/anime-sr/a.dll", "vapoursynth/b.dll" }) if (v10.find(Bytes(h.root / f)) != v10.npos && fs::exists(h.root / f)) now = true, std::ofstream(h.root / f, std::ios::binary | std::ios::app) << "x";
            hurt += now; h.net.down = true; if (now) for (const char* id : { "artcnn", "vapoursynth-python" }) fs::remove_all(h.root / "previous" / id);   // nor does this PC have it any more
            const std::string t = look(h, h.Run("newest", "", "put")); if (t.find("not its files") != t.npos || t.find("open") != t.npos) bad += "\n" + std::to_string(at) + ": " + t; }
        CHECK_EQ("a cut on the way to the tested set:" + bad, std::string("a cut on the way to the tested set:")); CHECK_MSG(hurt > 2, "only %d were damaged", hurt); }
    {   // the list's version failed here, its maker has no page, and the next list names it no more: nothing is said of it
        Home h("no-page"); h.page = false; start(h, true); h.test.bad = "b-1.1.dll"; const std::string first = look(h, h.Run("newest")); h.pinned = "1.0";
        CHECK_EQ(first + " | " + look(h, h.Run("newest")), std::string("1 a-1.0.dll b-1.0.dll 1.1 failed; 1.0 refused 1.0 refused | 0 a-1.0.dll b-1.0.dll; 1.0 refused 1.0 refused")); }
    {   // which parts of a package stay with a kept one is what components.json says of them: HelixSR's parts all need its common files, no other one of them
        const auto at = [](const char* id) { return CatalogueIndex(id, "windows", "x64"); }; const int common = at("helixsr-common"), fg = at("helixsr-fg"), lite = at("helixsr-fsr4lite"), dlss = at("nvidia-dlss");
        const auto left = [&](const char* keeps) { Newest n; n.keep = { keeps }; Package p{ nullptr, { common, fg, lite, dlss }, { common, fg, lite, dlss } }; Stays(p, n); std::string t; for (int i : p.here) t += std::string(kCatalogue[i].id) + " "; t += "|"; for (int i : p.beside) t += std::string(" ") + kCatalogue[i].id; return t; };
        CHECK_EQ(left("nvidia-dlss"), std::string("helixsr-common helixsr-fg helixsr-fsr4lite |")); CHECK_EQ(left("helixsr-fg"), std::string("nvidia-dlss | helixsr-common helixsr-fsr4lite")); }
    for (const bool grows : { true, false }) {   // a file that only one of the two versions has: it comes with that version and goes with it, there and back; the user's own beside it stays
        Home h(grows ? "grows" : "shrinks"); h.pair = !grows; start(h, true, false); h.pair = grows; h.pinned = "1.1"; const fs::path at = h.root / "pmml/graphs/anime-sr"; std::ofstream(at / "mine.txt") << "x";
        const auto lies = [&] { std::string t; std::vector<fs::path> all = update::FilesBelow(at); std::sort(all.begin(), all.end()); for (const fs::path& f : all) t += f.string() + " "; return t; };
        const std::string before = lies(); h.Run("newest"); const std::string in = lies(); player(h); const int gets0 = h.net.gets; h.Run("newest", "", "put"); const char *two = "a.dll b.dll mine.txt ", *one = "a.dll mine.txt ";
        CHECK_EQ(before + "| " + in + "| " + lies() + std::to_string(h.net.gets - gets0), std::string(grows ? one : two) + "| " + (grows ? two : one) + "| " + (grows ? one : two) + "0"); }
    {   // Setup or a person put the list's version in, without a trial: a player's word brings the one before back all the same
        Home h("by-hand"); start(h, true); h.Run("run", "artcnn"); h.Run("run", "vapoursynth-python"); const std::string in = look(h, 0); player(h); const int gets0 = h.net.gets; const std::string t = look(h, h.Run("newest", "", "put"));
        CHECK_EQ("put in by a person: " + in + ", then " + t + " " + std::to_string(h.net.gets - gets0), std::string("put in by a person: 0 a-1.1.dll b-1.1.dll; 1.1 1.1, then 0 a-1.0.dll b-1.0.dll 1.1 failed; 1.0 refused 1.0 0")); }

    // whether a part here can use a file is asked in every state, not only of a version that was taken. h: what the last row fetched
    Home ahead("ahead"); ahead.pair = true; ahead.Run("run", "artcnn"); ahead.Core("1.0"); ahead.net.list = "1.2"; ahead.Run("newest"); had = ahead.net.gets;
    set(ahead, "a version ahead of the list, with the file the core knows", ahead.Run("newest"), "0 a-1.2.dll b-1.0.dll", 0);
    ahead.pinned = "1.1"; ahead.Core("1.1"); set(ahead, "the next core knows the list's file alone: it comes", ahead.Run("newest"), "0 a-1.2.dll b-1.1.dll", 2); set(ahead, "once", ahead.Run("newest"), "0 a-1.2.dll b-1.1.dll", 0);
    Home card("card"); card.pair = true; card.gpu = L"NVIDIA GeForce RTX 5090"; card.Run("run", "artcnn"); card.Core("1.0", "", "RTX 40"); card.net.list = "1.1"; had = card.net.gets;
    set(card, "a card that takes any build", card.Run("newest"), "0 a-1.1.dll b-1.1.dll", 2); card.gpu = L"NVIDIA GeForce RTX 4080";
    set(card, "another card that takes one build alone: it comes back", card.Run("newest"), "0 a-1.1.dll b-1.0.dll", 1); set(card, "and stays", card.Run("newest"), "0 a-1.1.dll b-1.0.dll", 0);
    Home behind("behind"); behind.pair = true; behind.Run("run", "artcnn"); behind.Core("1.0"); behind.pinned = "1.1"; behind.net.list = "1.0"; had = behind.net.gets;
    set(behind, "the new list is here, the new core is not: its file stays", behind.Run("newest"), "0 a-1.0.dll b-1.0.dll", 0); set(behind, "for a person's repair too", behind.Run("run", "artcnn"), "0 a-1.0.dll b-1.0.dll", 0);
    behind.Core("1.1"); set(behind, "the core is here: both come", behind.Run("newest"), "0 a-1.1.dll b-1.1.dll", 2);

    // the two newer members of the record: what a newer PushMPC wrote into them stays
    State s; std::string err; CHECK(JsonParse("{\"off\": true, \"later\": [1, 2]}", s.newest, err)); Newest n = NewestOf(s); n.keep = { "xess" }; Put(s, n);
    CHECK_EQ(JsonText(s.newest), std::string("{\"off\": true, \"keep\": [\"xess\"], \"later\": [1, 2]}"));
}
