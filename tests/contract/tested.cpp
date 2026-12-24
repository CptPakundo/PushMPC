// Module "tested": the self-test's word on a method and where it goes (logic/components/tested.h): who is asked, when again, and that a refused method stays refused on this card until the test
// says another word, and on this card alone. That the core's list reads the same record: tests/e2e/installed_parts_test.cpp. No GPU, no file.
#include "logic_test.h"
#include "../../logic/components/tested.h"
#include <functional>

using namespace pm::components;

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
