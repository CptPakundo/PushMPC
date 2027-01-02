// Module "tested": the self-test's word on a method and where it goes (logic/components/tested.h): who is asked, when again, and that a refused method stays refused on this card until the test
// says another word, and on this card alone. That the core's list reads the same record: tests/e2e/installed_parts_test.cpp. No GPU, no file.
#include "logic_test.h"
#include "../../logic/components/cuts.h"
#include "../../logic/components/tested.h"
#include <chrono>
#include <filesystem>
#include <functional>

using namespace pm::components;

LOGIC_MODULE(cuts)   // on how many evenings a clock ended the test of a version: the one owner (logic/components/cuts.h)
{
    constexpr int64_t kH = 3600, kNine = 1800000000;   // 21:00 of a day called "1"
    // each: hours after the first one, the date the PC shows, the version; then what was counted before it, and with it
    const struct { const char* label; double h; const char* day; const char* version; int before, with; } steps[] = {
        { "the first", 0, "1", "1.0", 0, 1 }, { "again after ten minutes", 0.2, "1", "1.0", 0, 1 }, { "past midnight, the same evening", 3.5, "2", "1.0", 0, 1 }, { "the next morning", 11, "2", "1.0", 1, 2 },
        { "that noon, the date of that morning", 15, "2", "1.0", 1, 2 }, { "a clock set back a year counts nothing", -8760, "-364", "1.0", 1, 2 }, { "and a day after that one", -8730, "-363", "1.0", 2, 3 }, { "another version begins anew", -8729, "-363", "1.1", 0, 1 } };
    State s; Newest n; for (const auto& c : steps) {
        const When now{ kNine + int64_t(c.h * double(kH)), c.day }; const int before = CutsBefore(n, "core", c.version, now), with = NoteCut(n, "core", c.version, now); Put(s, n); State read; CHECK(StateFrom(StateText(s), read) == Reads::Yes); n = NewestOf(read);
        CHECK_EQ(std::string(c.label) + ": " + std::to_string(before) + " " + std::to_string(with), std::string(c.label) + ": " + std::to_string(c.before) + " " + std::to_string(c.with)); }
    Newest all; int most = 0; for (int h = 0; h <= 30; h += 3) most = NoteCut(all, "x", "1", { kNine + h * kH, h < 3 ? "1" : h < 27 ? "2" : "3" }); CHECK_EQ(most, 2);   // one try every three hours, day and night: a day ends it
    CHECK(!ForgetCut(n, "core", "1.0") && n.cut.size() == 1 && ForgetCut(n, "core", "1.1") && n.cut.empty());   // another version that passes says nothing of this one
    CHECK(CutsBefore(n, "filter", "1.1", { kNine, "1" }) == 0 && pm::update::Seconds(30, 0) == 30 && pm::update::Seconds(30, 1) == 120 && pm::update::Seconds(240, 1) == 480 && pm::update::Seconds(900, 2) == 900 && Now().day.size() == 10);
    // one that went in untested: said as long as that version is the installed one and has not passed
    std::error_code ec; const fs::path root = fs::temp_directory_path() / ("pm-untested-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())); fs::create_directories(root, ec); const auto says = [&](const char* core) { return SayUntested(NewestOf(Load(root)), [&](const std::string& id) { return std::string(id == "core" ? core : ""); }); };
    NoteUntested(root, "core", { "1.4", "it did not end" }); const std::string first = says("1.4"), other = says("1.5"); ForgetUntested(root, "core", "1.5", true); const std::string still = says("1.4"); ForgetUntested(root, "core", "1.4", false);
    CHECK_EQ(first + "|" + other + "|" + (still == first ? "still" : still) + "|" + says("1.4"), std::string(" The core 1.4 went in without a passed self-test: it did not end.||still|")); // ... for want of its methods' trial: a start-up check that passes alone says nothing of them
    NoteUntested(root, "core", { "1.4", pm::update::kNotRun }); const std::string word = says("1.4"); ForgetUntested(root, "core", "1.4", false); const bool stays = !word.empty() && says("1.4") == word; ForgetUntested(root, "core", "1.4", true); CHECK_MSG(stays && says("1.4").empty(), "the methods' word: '%s', then '%s'", word.c_str(), says("1.4").c_str());
    fs::remove_all(root, ec);
}

LOGIC_MODULE(tested)
{
    const auto part = [](State& s, const char* id, const char* file) { Record& r = s[id]; r.Set(Status::Installed, By::Auto, ""); r.version = "1"; r.files = { { std::string(id) + "/a.dll", 1, std::string(64, *file), {} } }; };
    State pc; part(pc, "core", "A"); part(pc, "core-amd", "B"); part(pc, "nvidia-dlssg-extra", "C"); part(pc, "nvidia-dlss", "D");
    std::set<std::string> known;
    const auto asks = [&](const State& s) {
        std::string t; for (const Asking& a : Untested(s, [&](const std::string& k) { return known.count(k) > 0; })) { t += (t.empty() ? "" : " | ") + a.part + ":"; for (const std::string& m : a.methods) t += " " + m.substr(m.find('/') + 1); known.insert(a.keys.begin(), a.keys.end()); }
        return t; };
    struct Row { const char* label; const char* part; const char* file; const char* want; };
    for (const Row& r : { Row{ "a new PC", "", "", "core: nvidia.dlss nvidia.dlssglite port.dlssg | core-amd:" }, Row{ "nothing new", "", "", "" }, Row{ "a maker's other file", "nvidia-dlssg-extra", "E", "core: nvidia.dlssglite port.dlssg" },
                          Row{ "a part of the engine", "core-amd", "F", "core-amd:" }, Row{ "a part came", "amd-fidelityfx", "G", "core-amd: amd.fsr amd.fsr4 amd.fsrfg" }, Row{ "the core", "core", "H", "core: nvidia.dlss nvidia.dlssglite port.dlssg" } }) {
        if (*r.part) part(pc, r.part, r.file);
        CHECK_EQ(std::string(r.label) + ": " + asks(pc), std::string(r.label) + ": " + r.want);
    }
    { State away = pc; known.clear(); away["core"].moving = true; away["core-amd"].Set(Status::Removed, By::User, ""); CHECK_EQ(asks(away), std::string()); }

    const On here{ "1", "610.1", "10DE:2B85" }; const std::string lite = "nvidia.dlssglite", why = "its picture is a plain blend of its two neighbours";
    const auto barred = [&](const State& s, const On& on = On{ "1", "610.1", "10DE:2B85" }) { const Verdict v = Judge(Find(s, "core"), on, "nvidia.dlssglite"); return v.use == Use::Refused ? v.why : std::string("offered"); };
    const auto says = [&](State s, const std::string& word) { TakeWords(s, here, { { "core/nvidia.dlssglite", word } }, "T"); return s; };
    State no = says(pc, "refused; " + why); no = says(no, "refused; " + why);
    CHECK_EQ(barred(no), why); CHECK(no.at("core").refused.size() == 1 && Judge(Find(no, "core"), here, "nvidia.dlssg") && Judge(Find(no, "core"), here));   // the method alone
    { State read; CHECK(StateFrom(StateText(no), read) == Reads::Yes); CHECK_EQ(barred(read), why); CHECK_EQ(barred(read, { "1", "610.1", "10DE:2684" }), std::string("offered")); }
    for (const auto& [label, on] : { std::pair{ "another driver", On{ "1", "611.0", "10DE:2B85" } }, { "another core", On{ "2", "610.1", "10DE:2B85" } } }) CHECK_EQ(std::string(label) + ", not asked yet: " + barred(no, on), std::string(label) + ", not asked yet: " + why);
    CHECK_EQ("another card, the same driver: " + barred(no, On{ "1", "610.1", "10DE:2684" }), std::string("another card, the same driver: offered"));
    { State s = no; Anew(s, "nvidia-dlssg-extra", kCatalogue); CHECK_EQ("its maker's other file, not asked yet: " + barred(s), "its maker's other file, not asked yet: " + why); }
    { State s = no; part(s, "core", "K"); CHECK_EQ("the core's other files, not asked yet: " + barred(s), "the core's other files, not asked yet: " + why); CHECK_EQ("and asked: " + barred(says(s, "pass; ran")), std::string("and asked: offered")); }
    {   // a PC with two cards: each has the test's word and its players' starts for itself; with no card named the method is out only when it is out on both
        const std::vector<On> two{ { "1", "610.1", "10DE:2B85" }, { "1", "610.1", "10DE:2684" } };
        const auto each = [&](const State& s) { return barred(s, two[0]) + " | " + barred(s, two[1]) + " | " + (Judge(Find(s, "core"), two, "nvidia.dlssglite") ? "offered" : "out"); };
        const auto on = [&](State s, const On& c, const char* word) { TakeWords(s, c, { { "core/nvidia.dlssglite", word } }, "T"); return s; };
        CHECK_EQ(each(no), why + " | offered | offered"); CHECK_EQ(each(on(no, two[1], "pass; ran")), why + " | offered | offered");
        const State both = on(no, two[1], "refused; it is black"); CHECK_EQ(each(both), why + " | it is black | out"); CHECK_EQ(each(on(both, two[0], "pass; ran")), std::string("offered | it is black | offered"));
        const auto start = [&](State& s, const char* process, const char* state, const char* date, const char* card) { Fold(s, { { {}, { "core", process, state, lite, FilesId(s.at("core")), "1", "610.1", date, "", "", card } } }, [](const std::string&) { return false; }); };
        State s = pc; for (const auto& [process, date, card] : { std::tuple{ "1-1", "T1", "10DE:2B85" }, { "2-1", "T2", "10DE:2684" } }) start(s, process, kStarted, date, card);
        CHECK_EQ("one lost start on each: " + each(s), std::string("one lost start on each: offered | offered | offered"));
        start(s, "3-1", kStarted, "T3", "10DE:2B85"); const std::string lost = barred(s, two[0]); CHECK(lost.find("twice in a row") != lost.npos); CHECK_EQ(each(s), lost + " | offered | offered");
        start(s, "4-1", kPassed, "T4", "10DE:2684"); CHECK_EQ("the other card's pass: " + each(s), "the other card's pass: " + lost + " | offered | offered");
        start(s, "5-1", kPassed, "T5", "10DE:2B85"); CHECK_EQ("its own pass: " + each(s), std::string("its own pass: offered | offered | offered"));
        Record whole = pc.at("core"); whole.refused = { { FilesId(whole), "", "1", "610.1", "", "it ends the player while it loads", "9-9", "", {} } };   // on no card yet: whichever it is
        CHECK(!Judge(&whole, two) && !Judge(&whole, two[1]));
    }
    for (const auto& [word, want] : { std::pair{ "pass; ran", "offered" }, { "none; not for this card", why.c_str() }, { "device lost; x", why.c_str() } }) CHECK_EQ(std::string(word) + ": " + barred(says(no, word)), std::string(word) + ": " + want);

    {   // did a run put files in: a maker's other file, a part more or one less did; words about them did not, and PushMPC's own parts are told by their manifests
        const auto other = [&](const std::function<void(State&)>& run) { State s = pc; run(s); return Laid(s) != Laid(pc); };
        CHECK(other([&](State& s) { part(s, "nvidia-dlss", "Z"); }) && other([&](State& s) { part(s, "xess", "Z"); }) && other([](State& s) { s["nvidia-dlss"].Set(Status::Removed, By::User, ""); }));
        CHECK(!other([](State& s) { s["nvidia-dlss"].trying = true; Pass(s["nvidia-dlss"].passed, { "1", "9", "" }, "T", { "core/nvidia.dlss" }); }) && !other([&](State& s) { TakeWords(s, here, { { "core/nvidia.dlssglite", "refused; x" } }, "T"); }) && !other([&](State& s) { part(s, "core", "Z"); }));
    }

    // a player that ran it says that it starts, not what its picture is like; its own refusal goes with its pass, and stays whatever the self-test says
    const auto note = [&](State& s, const char* process, const char* state, const char* date) { Fold(s, { { {}, { "core", process, state, lite, FilesId(s.at("core")), "1", "610.1", date, "", "" } } }, [](const std::string&) { return false; }); };
    { State s = no; note(s, "1-1", kPassed, "T1"); CHECK_EQ("a film ran it: " + barred(s), "a film ran it: " + why); }
    { State s = pc; note(s, "1-1", kStarted, "T1"); note(s, "2-1", kStarted, "T2"); const std::string lost = barred(s); CHECK(lost.find("twice in a row") != lost.npos); CHECK_EQ(barred(says(s, "pass; ran")), lost); note(s, "3-1", kPassed, "T3"); CHECK_EQ(barred(s), std::string("offered")); }
}
