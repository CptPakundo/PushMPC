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
    bool held = false; std::string heldIn;   // heldIn: this folder alone
    std::string Hash(const fs::path& p) override { std::error_code e; return fs::is_regular_file(p, e) ? Sha(Bytes(p)) : ""; }
    std::string Holders(const fs::path& p) override { return held || (!heldIn.empty() && p.filename() == heldIn) ? "player (pid 7)" : ""; }
};
struct Maker : Fetch {   // a file's bytes are its name; list = what its page names
    std::string list, other; int gets = 0, pages = 0, status = 200; bool down = false;   // down: no network
    discover::Sign sign = discover::Sign::Valid;
    bool Get(const Pinned& p, const fs::path& to) override { if (down) return false; ++gets; std::error_code e; fs::create_directories(to.parent_path(), e); std::ofstream(to, std::ios::binary) << discover::Leaf(p.url); return true; }
    int Page(const std::string&, std::string& body) override {
        if (down) return 0;
        ++pages; body.clear(); std::istringstream in(list);
        for (std::string v; in >> v;) for (const char* f : { "a-", "b-" }) { const std::string n = f + v + ".dll"; body += "<a href=\"" + n + "#sha256=" + Sha(v == other ? "other bytes" : n) + "\">" + n + "</a>"; }
        return status;
    }
    discover::Sign Signer(const fs::path&, std::string& who) override { who = "Vendor"; return sign; }
};
struct Test : Try {
    fs::path root; std::string bad, black, reset, crash; update::Trials trials; mutable int runs = 0; int ran = 0; update::Said said = update::Said::Runs; std::string on;   // on: the one card it is black on, "" = each; bad: the file that does not run here; said: of the others
    // black: the file with which the engine's own method makes a black picture; the self-test's report of it goes the updater's way; reset: with which the graphics device goes away; crash: with which the self-test ends
    // before it has said a word. The core leaves its notes there as in a film
    update::Methods Self(const std::string& card, const std::set<std::string>& methods) const {
        update::Methods r; const std::string is = Bytes(root / "pmml/graphs/anime-sr/a.dll"); const State s = Load(root); const Record* core = Find(s, "core"); ++runs;
        if (core) for (const std::string& m : methods) WriteNote(root, { "core", "test-" + std::to_string(runs), is == crash ? kStarted : kPassed, m.substr(m.find('/') + 1), FilesId(*core), "1.0", "32.1", "2026-12-16T00:00:" + std::to_string(10 + runs) + "Z", "", "" });
        if (is == crash) return r;
        for (const std::string& m : methods) r[m] = is == reset ? "device lost; it does not run at picture 1" : (is == black || black == "*") && (on.empty() || on == card) ? "refused; its picture is black" : "pass; artcnn"; return r; }
    void Before(const std::vector<std::string>& ids) override { if (!black.empty()) trials.Before(Served(ids), [&](const std::string& card, const std::string&, const std::set<std::string>& m) { return Self(card, m); }); }
    update::Word After(const std::vector<std::string>& ids) override { ++ran; if (!black.empty()) return trials.After(Served(ids), [&](const std::string& card, const std::string&, const std::set<std::string>& m) { return Self(card, m); }); for (const char* f : { "pmml/graphs/anime-sr/a.dll", "vapoursynth/b.dll" }) if (!bad.empty() && Bytes(root / f) == bad) return { update::Said::Lost, "it does not load" }; return { said, "", said == update::Said::Runs ? std::map<std::string, update::Methods>{ { "", { { "core/anime.artcnn", "pass; artcnn" } } } } : std::map<std::string, update::Methods>{} }; }
};
struct Home {   // one install with its command line
    fs::path root; Disk disk; Maker net; Test test; std::string pinned = "1.0", blocked, trust = "hash", driver = "32.1", range = ">=1 <9", number; bool two = false, pair = false; std::vector<std::string> said, cards{ "" };
    explicit Home(const char* name) : root(fs::temp_directory_path() / ("pm-newest-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + name)) {
        test.root = root; fs::create_directories(root);
        State s; Record& r = s["onnxruntime"]; r.Set(Status::Installed, By::Auto, ""); r.version = "1.0"; r.files = { { "pmml/ort.dll", 1, "AA", {} } }; Save(root, s);   // what the part under test needs
    }
    ~Home() { std::error_code e; fs::remove_all(root, e); }
    std::string Pins() const {
        const auto row = [&](const char* id, const std::string& folder, const std::string& f) { const std::string n = f + "-" + pinned + ".dll"; return std::string("\"") + id + "\": {\"version\": \"" + (f == "b" && !number.empty() ? number : pinned) + "\", " + (f == "b" || !range.empty() ? "\"accepts\": \"" + (f == "b" ? ">=1 <9" : range) + "\", " : std::string()) + "\"files\": [{\"rel\": \"" + folder + "/" + f + ".dll\", \"url\": \"https://m/" + n + "\", \"sha256\": \"" + Sha(n) + "\", \"size\": " + std::to_string(n.size()) + "}" + (pair && f == "a" ? ", {\"rel\": \"" + folder + "/b.dll\", \"url\": \"https://m/b-" + pinned + ".dll\", \"sha256\": \"" + Sha("b-" + pinned + ".dll") + "\", \"size\": " + std::to_string(n.size()) + "}" : std::string()) + "]}, "; };
        return "{" + row("artcnn", "pmml/graphs/anime-sr", "a") + row("vapoursynth-python", "vapoursynth", "b") + "\"blocked\": [{\"sha256\": \"" + Sha(blocked) + "\", \"why\": \"it stops films\"}], \"upstream\": [{\"name\": \"m\", \"rows\": [\"artcnn\"" + (two ? ", \"vapoursynth-python\"" : "") +
               "], \"trust\": \"" + trust + "\", \"signer\": \"Vendor\", \"feed\": \"https://m/list\", \"form\": \"links\", \"pattern\": \"^[ab]-(?P<v>[0-9.]+)\\\\.dll$\", \"templates\": {\"a\": \"https://m/a-{v}.dll\", \"b\": \"https://m/b-{v}.dll\"}}]}";
    }
    // the core that is here says which bytes of the part's second file it knows, the first of them and what it takes besides
    void Core(const std::string& knows, const std::string& also = "") const {
        fs::create_directories(root / "core"); std::ofstream(root / "core" / kManifestFile, std::ios::binary) << "version=1\ncontract={\"knows\": [{\"feature\": \"High\", \"file\": \"pmml/graphs/anime-sr/b.dll\", \"sha256\": \"" << Sha("b-" + knows + ".dll") << "\""
            << (also.empty() ? "" : ", \"also\": [\"" + Sha("b-" + also + ".dll") + "\"]") << "}]}\n"; }
    int Run(const std::string& command, const std::string& id = "", const std::string& flag = "") {
        Args a; a.command = command; a.root = root; a.id = id; a.os = "windows"; a.op = "install"; a.look = flag == "look"; a.put = flag == "put"; a.off = flag == "off"; if (flag == "list") a.gpu = L"10DE:2B85:test GPU"; net.shut.clear(); net.silent.clear(); net.heard.clear(); said.clear();
        return Command(a, { disk, net, nullptr, [](const fs::path&) { return std::make_shared<int>(); }, [&](const fs::path&, std::string& t) { t = Pins(); return true; }, [&](const std::string& l) { said.push_back(l); }, [](const fs::path& r) { TakeNotes(r, r, [](const std::string&) { return false; }); }, &test, [&](Facts&) { std::vector<On> all; for (const std::string& c : cards) all.push_back({ "1.0", driver, c }); return all; } });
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
    pc.pinned = "1.8"; pc.disk.heldIn = "core"; const int tests = pc.test.ran;
    row("the list is ahead of the maker's page, a film plays", pc.Run("newest"), "2 a-1.7.dll 1.8 ready"); CHECK_EQ(gets, 1); CHECK_EQ(pc.test.ran, tests);   // its folder is free: its test must not run beside a film
    row("the film goes on: loaded once", pc.Run("newest"), "2 a-1.7.dll 1.8 ready"); CHECK_EQ(gets, 0); pc.disk.heldIn.clear();
    row("the film is over", pc.Run("newest", "", "put"), "0 a-1.8.dll"); CHECK_EQ(gets, 0); CHECK(NewestOf(Load(pc.root)).taken.empty());
    pc.net.list = "1.9"; pc.net.status = 403;
    row("asked too often", pc.Run("newest"), "0 a-1.8.dll"); CHECK_EQ(pages, 1); pc.net.status = 200;

    // a part a new list names and this PC lacks: loaded beside the film, in when nobody holds its folder, once; another part of its maker's package is here and stays as it is
    Home lack("lack"); lack.two = true; lack.Run("run", "vapoursynth-python"); std::ofstream(lack.root / "vapoursynth/python.exe") << "its mark"; lack.net.list = "1.0"; lack.disk.held = true;
    const auto missing = [&](const char* label, const std::string& flag, const std::string& want) {
        const int gets0 = lack.net.gets, ran0 = lack.test.ran; const std::string t = lack.Is(lack.Run("newest", "", flag)); const State s = Load(lack.root); const auto r = s.find("artcnn");
        const std::string is = t + ", " + (r == s.end() ? "none" : Word(r->second)) + (r != s.end() && r->second.trying ? " trying" : "") + " " + std::to_string(NewestOf(s).waiting.size()) + " " + std::to_string(lack.net.gets - gets0) + " " + std::to_string(lack.test.ran - ran0);
        CHECK_EQ(std::string(label) + ": " + is, std::string(label) + ": " + want); if (is != want) for (const std::string& l : lack.said) printf("    %s\n", l.c_str()); };   // what waits, what was loaded, what was tested
    missing("nobody says which card", "", "0  b-1.0.dll, none 0 0 0");
    missing("a film plays: loaded", "list", "2  b-1.0.dll, none 1 1 0");
    missing("the film goes on", "list", "2  b-1.0.dll, none 1 0 0"); lack.disk.held = false;
    missing("nobody holds it", "put", "0 a-1.0.dll b-1.0.dll, installed trying 0 0 0");
    missing("once", "list", "0 a-1.0.dll b-1.0.dll, installed trying 0 0 0"); { std::error_code e; CHECK(fs::is_empty(lack.root / kNewFolder, e)); }
    { Args a; a.command = "run"; a.op = "uninstall"; a.id = "artcnn"; a.root = lack.root; a.os = "windows"; CHECK_EQ(Command(a, { lack.disk, lack.net, nullptr, [](const fs::path&) { return std::make_shared<int>(); }, [&](const fs::path&, std::string& t) { t = lack.Pins(); return true; }, [](const std::string&) {} }), 0); }
    missing("the user removed it: it stays away", "list", "0  b-1.0.dll, removed 0 0 0");

    // a test that gave no answer: the version that works stays and nothing is said against the other; the next check tries it, not every player that closes
    Home quiet("quiet"); const auto asks = [&](const char* label, const std::string& flag, const std::string& want, int ran, int got) {
        const int had = quiet.test.ran, gets0 = quiet.net.gets; const std::string t = quiet.Is(quiet.Run("newest", "", flag)); const Record r = Load(quiet.root).at("artcnn");
        CHECK_EQ(std::string(label) + ": " + t + (r.trying ? " trying" : "") + (r.passed.date.empty() ? "" : " passed") + (r.refused.empty() ? "" : " refused") + " " + std::to_string(quiet.test.ran - had) + " " + std::to_string(quiet.net.gets - gets0), std::string(label) + ": " + want + " " + std::to_string(ran) + " " + std::to_string(got)); };
    quiet.net.list = "1.1"; quiet.Run("run", "artcnn"); quiet.test.said = update::Said::Silent;
    asks("the test says nothing: back, no blame", "", "2 a-1.0.dll 1.1 later", 1, 1);
    asks("a player closed: it rests", "put", "0 a-1.0.dll 1.1 later", 0, 0);
    asks("the next check tries it, from what is here", "", "2 a-1.0.dll 1.1 later", 1, 0); quiet.test.said = update::Said::Runs;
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
        back.pinned = "1.1"; back.Core("1.1"); back.net.list = "1.1 1.2"; set(back, "a new list has a tested set of its own, and no more", back.Run("newest"), "0 a-1.1.dll b-1.1.dll", 2);
    }

    // the two newer members of the record: what a newer PushMPC wrote into them stays
    State s; std::string err; CHECK(JsonParse("{\"off\": true, \"later\": [1, 2]}", s.newest, err)); Newest n = NewestOf(s); n.keep = { "xess" }; Put(s, n);
    CHECK_EQ(JsonText(s.newest), std::string("{\"off\": true, \"keep\": [\"xess\"], \"later\": [1, 2]}"));
}
