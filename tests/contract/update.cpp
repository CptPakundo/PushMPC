// Module "update": contract check of the update loop (logic/update/update.h) on a temp folder: a fake unit list
// a <- b <- c (b requires a, c requires b) + d (alone); no download, no registry, no install folder. One table of
// apply cases, asserted on the folder contents on disk; then the plan rules.
#include "logic_test.h"
#include "../../logic/update/card_wait.h"
#include "../../logic/update/trial.h"
#include "../../logic/update/update.h"
#include <atomic>
#include <chrono>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include "../../platform/gpu/adapter.h"   // which cards, and which first
#include "../../platform/os/files.h"
#include "../../platform/os/updater_launch.h"
#include "../../platform/store/own_root.h"   // the Auto tick's rows: this run's own registry root

using namespace pm::update;
using pm::components::Check; using pm::components::Install; using pm::components::Kind; using pm::components::Signature;

namespace {
const Row kFake[] = {
    { "a", Kind::Built, "a", "previous/a", "", Install::Required, Check::CoreStartup, Signature::Release, false },
    { "b", Kind::Built, "b", "previous/b", "a", Install::Required, Check::CoreStartup, Signature::Release, false },
    { "c", Kind::Built, "c", "previous/c", "b", Install::Required, Check::FilterRegister, Signature::Release, false },
    { "d", Kind::Built, "d", "previous/d", "", Install::IfPresent, Check::None, Signature::Release, true },
};
std::string Read(const fs::path& p) { std::ifstream s(p, std::ios::binary); std::stringstream b; b << s.rdbuf(); return s ? b.str() : "-"; }
void Put(const fs::path& p, const std::string& v) { fs::create_directories(p.parent_path()); std::ofstream(p, std::ios::binary) << v; }
struct Cut {};   // the power goes: nothing after it reaches the disk
struct DiskFs : Fs {   // as strict as Windows: a name that is taken is not moved onto, a missing file has no hash
    int moves = 0, left = -1, asked = 0, quiet = 0; bool full = false; std::string held;   // left: changes until the power goes; held: the folder a player holds, from question `quiet` on; full: no file can be written
    void Step() { if (left >= 0 && left-- == 0) throw Cut{}; }
    bool Move(const fs::path& a, const fs::path& b) override { Step(); moves++; std::error_code e; fs::create_directories(b.parent_path(), e); if (fs::exists(b)) return false; fs::rename(a, b, e); return !e; }
    bool Exists(const fs::path& p) override { return fs::exists(p); }
    void Remove(const fs::path& p) override { if (!fs::exists(p)) return; Step(); std::error_code e; fs::remove_all(p, e); }
    bool RemoveFile(const fs::path& p) override { if (!fs::exists(p)) return true; Step(); std::error_code e; return fs::remove(p, e); }
    bool Write(const fs::path& p, const std::string& text) override { Step(); return !full && Fs::Write(p, text); }
    std::string Hash(const fs::path& p) override { return fs::is_regular_file(p) ? std::to_string(std::hash<std::string>{}(Read(p))) : ""; }
    Users Holders(const std::vector<fs::path>& at) override { return { std::any_of(at.begin(), at.end(), [&](const fs::path& p) { return p.filename() == held; }) && asked++ >= quiet ? "player (pid 7)" : "" }; }
};
struct FakeChecks : Checks {
    std::function<void()> at;   // what a check finds when it runs
    std::map<std::string, int> evenings; std::string noted;   // the owner of the evenings: those before this one, and what was written now
    int CutBefore(const Row& r, const std::string& version) override { return version == "2" ? evenings[r.id] : 0; }
    void CutNow(const Row& r, const std::string& version) override { noted += r.id + version; }
    bool unsure = false, bothCut = false; int needs = 0; std::string fail; std::string began, after;   // unsure: a failing check is no verdict; needs: it does not fail, it takes so many times its time; bothCut: as the installed one's did; fail: "b" fails b's check, "B" = b's check does not count
    bool card = true, taken = false; int cards = 0;   // card: it is free when the run begins; taken: and not any more while the first check runs, before anything moved; cards: so often it was asked
    bool Card() override { ++cards; return card; }
    void Before(const Row& r) override { began += r.id; later = taken; }
    std::optional<std::string> After(const Row& r) override { if (at) at(); after += r.id; if (fail.find(r.id) != std::string::npos) { later = unsure; cut = needs * 10 > Seconds(10, before); both = cut && bothCut && r.id == fail.substr(0, 1) ? "both" : ""; if (needs && !cut) return ""; return cut ? kSayCut : "fails"; } if (!fail.empty() && fail[0] == (r.id[0] & ~32)) return {}; return ""; }
};
struct Case { const char* label; const char* staged; const char* fail; bool badHash, fresh; Outcome out; const char* disk; const char* slots; const char* record; const char* before; const char* checked; const char* cleared; const char* gone = ""; };
// the automatic check's ask (platform/os/updater_launch.h) with a slow fake launch: it waits for g_go (a minute at most: only an ask that waits for it sees that), never starts a process
HANDLE g_go = nullptr; std::atomic<int> g_starts{ 0 }, g_dones{ 0 }, g_launched{ 0 }; std::atomic<bool> g_left{ false };
bool SlowStart(const wchar_t* arg) { ++g_starts; WaitForSingleObject(g_go, 60000); g_left = true; return wcscmp(arg, L"--auto") == 0; }
void Done(bool launched, double) { g_launched += launched; ++g_dones; }
bool DonesReach(int n) { for (int i = 0; i < 6000 && g_dones < n; ++i) Sleep(10); return g_dones >= n; }
}  // namespace

LOGIC_MODULE(update_trial) {   // an update may not take a working method away: each method for itself, before and after
    const auto report = [](const char* vfg, const char* vsr) { return std::string("{\"tests\": 528, \"methods\": \"pass; 1 of 2\", \"methods.p/vfg\": \"") + vfg + "\", \"methods.p/vsr\": \"" + vsr + "\"}"; };
    const std::string both = report("pass; 2.2", "pass; 2.2"), cut = both.substr(0, both.size() - 9), late = report("cut short; x", "cut short; x");
    CHECK(CutShort(MethodsOf(cut), { "p/vfg", "p/vsr" }).size() == 2 && IsCut(CutShort(MethodsOf(cut), { "p/vfg" }).at("p/vfg")) && Passes(CutShort(MethodsOf(both), { "p/vfg" }).at("p/vfg")));
    // lost = what it says against a release of PushMPC's (which asks a second time: ReleaseTrial below); maker = what becomes of a maker's newer version
    const struct { const char* label; std::string before, after, lost, maker; } rows[] = {
        { "as before", both, both, "", "passed" },
        { "one refused, another passes", both, report("refused; it did not start", "pass; 2.3"), "p/vfg no longer works (refused; it did not start)", "back" },
        { "its files are gone", both, report("none; not installed", "pass; 2.3"), "p/vfg no longer works (none; not installed)", "back" },
        { "never passed here", report("refused; it did not start", "pass; 2.2"), both, "", "passed" },
        { "never passed here, says another word", report("none; not for this card", "pass; 2.2"), report("refused; it did not start", "pass; 2.3"), "", "passed" },
        { "the new trial crashed", both, cut, "p/vfg no longer works (its trial did not end); p/vsr no longer works (its trial did not end)", "back" },
        { "the installed one's trial crashed, the new one's too", cut, cut, "not counted", "stays out" },
        { "the installed one's crashed, the new one runs", cut, both, "", "passed" },
        { "the installed one's crashed, the new one does not run", cut, report("refused; it did not start", "none; not for this card"), "not counted", "stays out" },
        { "the graphics device was lost in the new trial", both, report("device lost; it does not run at picture 1", "pass; 2.3"), "not counted", "stays out" },
        { "it was lost with the installed one, the new one runs", report("device lost; x", "pass; 2.2"), both, "", "passed" },
        { "it was lost with the installed one, the new one does not run", report("device lost; x", "pass; 2.2"), report("refused; x", "pass; 2.3"), "not counted", "stays out" },
        { "it was lost under a method that never passed here", report("refused; x", "pass; 2.2"), report("device lost; x", "pass; 2.3"), "", "passed" },
        { "it was lost under one method, another one is taken away", both, report("device lost; x", "refused; its picture is black"), "p/vsr no longer works (refused; its picture is black)", "back" },
        { "nothing in it is for this card, before and after", report("none; not for this card", "none; not for this card"), report("none; not for this card", "none; not for this card"), "", "on trial" },
        { "nothing could be tried before, and the new trial was cut short", report("none; not for this card", "none; not for this card"), cut, "not counted", "stays out" },
        { "a clock ended the new trial", both, late, "not counted", "stays out, cut" },
        { "it ended the installed one's, the new one runs", late, both, "", "passed" },
        { "it ended the installed one's, the new one does not run", late, report("refused; x", "none; x"), "not counted", "stays out, cut" },
        { "it ended the new trial of a part that never ran here", report("none; x", "none; x"), late, "", "on trial" },
        { "a new method beside the old ones", both, "{\"methods.p/new\": \"refused; x\", \"methods.p/vfg\": \"pass\", \"methods.p/vsr\": \"pass\"}", "", "passed" },
    };
    for (const auto& r : rows) {
        const Word w = Judge(MethodsOf(r.before), MethodsOf(r.after));
        CHECK_EQ(std::string(r.label) + ": " + Counts(w).value_or("not counted") + " | " + (Stays(w) ? w.said == Said::Runs ? "passed" : "on trial" : w.said == Said::Lost ? "back" : w.cut ? "stays out, cut" : "stays out"), std::string(r.label) + ": " + r.lost + " | " + r.maker);
    }
    {   // what is held against the next files is asked for again when the device was lost while it was asked
        Trials t; int asked = 0; const Trials::Served one{ { "p", { "p/vfg" } } };
        const Trials::Run run = [&](const std::string&, const std::string&, const std::set<std::string>&) { return Methods{ { "p/vfg", ++asked == 1 ? "device lost; x" : "pass; 2.2" } }; };
        t.Before(one, run); t.Before(one, run); t.Before(one, run); CHECK_EQ(asked, 2);
    }
    // beside other programs a pass counts and a refusal does not
    const auto told = [](const Methods& m) { std::string t = "{"; for (const auto& [name, said] : m) t += (t.size() > 1 ? ", \"methods." : "\"methods.") + name + "\": \"" + said + "\""; return t + "}"; };
    const std::string busy = told(Beside(MethodsOf(report("refused; x", "pass; 2.3")), true)), vfgBusy = told(Beside({ { "p/vfg", "refused; x" } }, true));
    CHECK(Beside(MethodsOf(report("refused; x", "pass; 2.3")), false) == MethodsOf(report("refused; x", "pass; 2.3")) && Judge(MethodsOf(both), MethodsOf(busy)).said == Said::Silent && Judge(MethodsOf(both), MethodsOf(busy)).words.at("").size() == 1);
    // two made-up cards, the integrated one first in the system's order: the fast one is asked first, and what a method does on either decides, where it ran on that card before
    {
        std::vector<pm::GpuAdapter> pc(4); const uint64_t kSmall = 1, kSoft = 2, kFast = 3, kNew = 4; size_t at = 0; for (const uint64_t luid : { kSmall, kSoft, kFast, kNew }) pc[at++].luid = luid; pc[1].software = true;
        std::string order; for (const auto& a : pm::PlayingOf(pc, { kFast, kSoft, kSmall })) order += std::to_string(a.luid) + " "; for (const auto& a : pm::PlayingOf(pc, {})) order += std::to_string(a.luid);
        CHECK_EQ(order, std::string("3 1 4 134"));
        const struct { const char *label, *fast0, *fast1, *small0, *small1, *maker, *release, *asked; } cards[] = {
            { "both run on it", "pass", "pass", "pass", "pass", "passed", "", "fast small fast small" },
            { "it breaks on the other card", "pass", "pass", "pass", "refused; x", "back small", "p/vfg no longer works (refused; x)", "fast small fast small" },
            { "it breaks on the card that plays", "pass", "refused; x", "pass", "pass", "back fast", "p/vfg no longer works (refused; x)", "fast small fast" },
            { "the other card never ran it", "pass", "pass", "none; x", "refused; x", "passed", "", "fast small fast" },
            { "the other card's own trial breaks off", "pass", "pass", "", "", "passed", "", "fast small fast" },
            { "the card that plays never ran it", "none; x", "none; x", "pass", "refused; x", "back small", "p/vfg no longer works (refused; x)", nullptr },
            { "the other card was busy", "pass", "pass", "pass", "in use; x", "stays out", "later: other programs used the graphics card while it was tried", nullptr },
            { "the card that plays was busy, it breaks on the other one", "pass", "in use; x", "pass", "refused; x", "back small", "p/vfg no longer works (refused; x)", nullptr },
        };
        for (const auto& c : cards) {
            bool now = false; std::string asked; const auto says = [&](const std::string& card) { asked += (asked.empty() ? "" : " ") + card; const std::string s = card == "fast" ? now ? c.fast1 : c.fast0 : now ? c.small1 : c.small0; return s.empty() ? Methods{} : Methods{ { "p/vfg", s } }; };
            Trials t{ { "fast", "small" } }; const Trials::Served one{ { "p", { "p/vfg" } } }; const Trials::Run run = [&](const std::string& card, const std::string&, const std::set<std::string>&) { return says(card); };
            t.Before(one, run); now = true; const Word w = t.After(one, run); if (c.asked) CHECK_EQ(std::string(c.label) + ": " + asked, std::string(c.label) + ": " + c.asked);
            now = false; ReleaseTrial r({ "fast", "small" }); const ReleaseTrial::Ask ask = [&](const std::string& card, const std::set<std::string>&) { return says(card); }; r.Before({}, ask); now = true; const std::string got = r.After(ask).value_or("not counted");
            CHECK_EQ(std::string(c.label) + ": " + (w.said == Said::Lost ? "back " + w.card : Stays(w) ? "passed" : "stays out") + " | " + (r.Later() ? "later: " : "") + got, std::string(c.label) + ": " + c.maker + " | " + c.release);
        }
    }
    // a release of PushMPC's, p's two methods: what each ask of the new files says (the installed ones' first) | what becomes of it, the methods asked for; what went away under a method twice does not run here
    const std::string gone = report("device lost; x", "pass; 2.2"), vfgGone = "{\"methods.p/vfg\": \"device lost; x\"}", vfgRuns = "{\"methods.p/vfg\": \"pass; 2.3\"}", none = report("none; not for this card", "none; not for this card");
    const struct { const char* label; std::vector<std::string> said; const char* want; const char* asked; } trials[] = {
        { "both run before and after", { both, both }, "", "p/vfg p/vsr" },
        { "the device was lost once under the new one", { both, gone, vfgRuns }, "", "p/vfg p/vsr, p/vfg" },
        { "and once more", { both, gone, vfgGone }, "p/vfg no longer works (refused; the graphics card stopped answering twice while it was tried)", "p/vfg p/vsr, p/vfg" },
        { "and the second ask broke off", { both, gone, "" }, "p/vfg no longer works (refused; the graphics card stopped answering twice while it was tried)", "p/vfg p/vsr, p/vfg" },
        { "lost twice with the installed files: the other one counts alone", { gone, vfgGone, report("none; x", "pass; 2.3") }, "not counted", "p/vfg, p/vsr" },
        { "it did not run before: it is not asked for", { report("refused; x", "pass; 2.2"), report("", "pass; 2.2") }, "", "p/vsr" },
        { "nothing in it is for this card: no second start", { none }, "", "" },
        { "the installed files' own trial broke off: no second start", { "" }, "not counted", "" },
        { "refused beside other programs, then not", { both, busy, vfgRuns }, "", "p/vfg p/vsr, p/vfg" },
        { "a clock ended the new files' trial: no verdict, and no second one now", { both, late }, "cut: its self-test did not end in time", "p/vfg p/vsr" },
        { "it had ended the installed files' trial: nobody knows what the new ones may not take away", { late }, "cut, its methods were not tried, because the test of the version before did not end in time: the self-test of the installed version did not end in time", "" },
        { "it ended the one under a method, the other one is refused", { both, report("cut short; x", "refused; x") }, "p/vsr no longer works (refused; x)", "p/vfg p/vsr" },
        { "refused beside other programs, and once more: no verdict", { both, busy, vfgBusy }, "later: other programs used the graphics card while it was tried", "p/vfg p/vsr, p/vfg" },
    };
    for (const auto& k : trials) {
        size_t at = 0; std::string asked; ReleaseTrial t;
        const ReleaseTrial::Ask ask = [&](const std::string&, const std::set<std::string>& names) { if (at) { asked += at > 1 ? ", " : ""; std::string one; for (const std::string& n : names) one += (one.empty() ? "" : " ") + n; asked += one; } return MethodsOf(at < k.said.size() ? k.said[at++] : ""); };
        t.Before({}, ask); std::string got = t.After(ask).value_or("not counted"); if (t.Later()) got = "later: " + got; if (t.Cut()) got = "cut" + (t.Both().empty() ? "" : ", " + t.Both()) + ": " + got;
        CHECK_EQ(std::string(k.label) + ": " + got + " | " + asked, std::string(k.label) + ": " + k.want + " | " + k.asked);
    }
    // why new files that did not pass go in all the same, in words that are true of what happened; none where the installed ones passed
    for (const bool cut : { false, true }) for (const auto& [hadCut, hadFailed, want] : { std::tuple{ false, false, "" }, { false, true, cut ? "it did not end in time, and the version before does not pass it either" : "" },
        { true, true, cut ? "it did not end in time, and neither did that of the version before" : "it did not pass on the graphics card, and that of the version before did not end in time" } }) CHECK_EQ(Unproven(cut, hadCut, hadFailed), std::string(want));
    // the core's start-up check: exit codes, a star beside each that other programs used the card in; 26 is the card's step, 23 is not
    const struct { const char* label; std::vector<std::pair<int, bool>> said; int code; bool busy; size_t asked; } starts[] = {
        { "passes, also beside others", { { 0, true } }, 0, false, 1 }, { "the card's step fails, nobody beside", { { 26, false } }, 26, false, 1 }, { "a file does not load, whoever is beside", { { 23, true } }, 23, false, 1 },
        { "fails beside others, then passes", { { 26, true }, { 0, true } }, 0, false, 2 }, { "fails beside others, then alone", { { 26, true }, { 26, false } }, 26, false, 2 }, { "twice beside others", { { 26, true }, { 26, true } }, 26, true, 2 } };
    for (const auto& k : starts) {
        size_t at = 0; const Start s = AskStart([&] { return k.said.at(at++); }, [](int code) { return code == 26; });
        CHECK_MSG(s.code == k.code && s.busy == k.busy && at == k.asked, "start-up check: %s: %d, busy %d, asked %d times", k.label, s.code, int(s.busy), int(at));
    }
    // several parts of the engine: the worst of them; and only the methods that run on the files in question
    CHECK(Worst({ Said::Runs, "" }, { Said::Untried, "" }).said == Said::Runs && Worst({ Said::Runs, "" }, { Said::Silent, "" }).said == Said::Silent && Worst({ Said::Lost, "x" }, { Said::Silent, "" }).why == "x");
    const auto vsr = [](const std::string& t) { return Only(MethodsOf(t), { "p/vsr" }); };
    CHECK(Judge(vsr(both), vsr(report("refused; it did not start", "pass; 2.3"))).said == Said::Runs);
    const auto later = [](const std::string& t) { return Only(MethodsOf(t), { "p/later" }); };   // a method this core does not have yet
    CHECK(Judge(later(both), later(both)).said == Said::Untried && Judge(later(both), later(cut)).said == Said::Silent);
    // files that only one runtime of a method opens: what it did on another one says nothing of them, and a method that fell back from them took them away
    const std::string on = report("pass; pmml: OpenVINO on a card", "pass; 2.2"), off = report("pass; DirectML", "pass; 2.2");
    for (const auto& [label, before, after, want] : { std::tuple{ "on it, before and after", on, on, "1 p/vfg=pmml: openvino" }, { "on another one, before and after", off, off, "0 " }, { "it fell back", on, off, "3 " }, { "it took to it", off, on, "1 p/vfg=pmml: openvino" } }) {
        const Word w = Judge(Only(MethodsOf(before), { "p/vfg=pmml: openvino" }), Only(MethodsOf(after), { "p/vfg=pmml: openvino" }));
        CHECK_EQ(std::string(label) + ": " + std::to_string(int(w.said)) + " " + [&] { for (const auto& [card, m] : w.words) for (const auto& [method, said] : m) if (Passes(said)) return method; return std::string(); }(), std::string(label) + ": " + want);
    }
}
LOGIC_MODULE(update)
{
    {   // what waits for the graphics card is one value, and it has one end (card_wait.h)
        constexpr int64_t kDay = 24 * 3600, kNow = 1800000000; CardWait w = WaitFrom(""); CHECK(!w && WaitText(w).empty() && !w.Long(kNow) && !WaitFrom("{\"since\": 5}") && !WaitFrom("no value"));
        w.Note(kWaitsUpdate, false, kNow); w = WaitFrom(WaitText(w)); CHECK(w && w.what == kWaitsUpdate && w.since == kNow && !w.asked && !w.Long(kNow + 7 * kDay - 1) && w.Long(kNow + 7 * kDay));   // a restart in between
        w.Note(kWaitsParts, true, kNow + 3 * kDay); w.Note(kWaitsUpdate, false, kNow + 4 * kDay); w = WaitFrom(WaitText(w)); CHECK(w.what == kWaitsUpdate && w.since == kNow && w.last == kNow + 4 * kDay && w.asked); w.Note(kWaitsUpdate, false, kNow + 4 * kDay); CHECK(w.last == kNow + 4 * kDay + 1);   // another one comes while it waits: since the first, and a person's word stays
        w.Note(kWaitsUpdate, false, kNow - 9 * kDay); CHECK(w.since == kNow - 9 * kDay);   // a clock that was set back
    }
    const Rows rows(kFake);
    // label, staged units ("*": none, check every installed unit), failing check (upper case: not counted), hash mismatch, nothing installed before (first install) | outcome, folder versions a b c d, rollback slots a b c d, failure record, checks run before the swap (Before) and after it (After), records cleared, installed units with files missing (none)
    const Case cases[] = {
        { "all pass: all new, no record, the older slot dropped", "abcd", "", false, false, Outcome::Done, "2222", "1111", "", "abc", "abc", "abcd" },
        { "c alone passes: c and what it requires (a b, current) cleared", "c", "", false, false, Outcome::Done, "1121", "0010", "", "c", "c", "abc" },
        { "b fails, b+c+d changed: b and its dependant c back, d stays new, record b only", "bcd", "b", false, false, Outcome::RolledBack, "1112", "0001", "b", "bc", "b", "d" },
        { "a changed, unchanged b fails: a blamed and back, record a; c no longer checked", "a", "b", false, false, Outcome::RolledBack, "1111", "0000", "a", "abc", "ab", "" },
        { "a fails with a+c changed, b not: c requires a through b, so c goes back too; record a only", "ac", "a", false, false, Outcome::RolledBack, "1111", "0000", "a", "abc", "a", "" },
        { "c fails with a+c changed: both blamed (a is c's transitive requirement), both back, both recorded", "ac", "c", false, false, Outcome::RolledBack, "1111", "0000", "ac", "abc", "abc", "" },
        { "nothing staged, check all: abc checked after only, nothing moves, abc cleared", "*", "", false, false, Outcome::Done, "1111", "0000", "", "", "abc", "abc" },
        { "the same, b's folder holds a user's file alone: b is not asked", "*", "", false, false, Outcome::Done, "1111", "0000", "", "", "ac", "abc", "b" },
        { "all pass but c's check does not count: c not cleared (a b by b's check, d no check)", "abcd", "C", false, false, Outcome::Done, "2222", "1111", "", "abc", "abc", "abd" },
        { "staged hash mismatch: nothing moves", "abcd", "", true, false, Outcome::Restage, "1111", "0000", "", "", "", "" },
        { "first install, c fails: nothing to go back to, all stay new (Done, c named), record a b c", "abcd", "c", false, true, Outcome::Done, "2222", "----", "abc", "abc", "abc", "d" },
    };
    const fs::path tmp = fs::temp_directory_path() / ("pm-update-contract-" + std::to_string(std::hash<std::string>{}(std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))));
    for (auto& k : cases) {
        std::error_code ec; fs::remove_all(tmp, ec);
        if (!k.fresh) for (auto& r : kFake) { Put(tmp / r.folder / "v", "1"); Put(tmp / r.rollback / "v", "0"); }
        std::vector<Staged> st;
        for (const char* u = k.staged; *u && *u != '*'; u++) {
            const fs::path s = tmp / "staging" / std::string(1, *u);
            Put(s / "v", "2");
            st.push_back({ IndexOf(rows, std::string(1, *u)), "2", s, { { "v", k.badHash && *u == 'b' ? "x" : std::to_string(std::hash<std::string>{}("2")) } } });
        }
        DiskFs disk; FakeChecks chk; chk.fail = k.fail;
        std::string record, combo, want;   // each record carries the combination: every blamed unit at the staged version
        for (const char* u = k.record; *u; u++) want += std::string(1, *u) + "2";
        const ApplyResult r = Apply(rows, tmp, st, [&](const Row& u) { const bool here = !k.fresh && !strchr(k.gone, *u.id); Installed i{ here, "1", "", true }; if (here) i.files = { { "v", "" } }; return i; }, disk, chk, [&](const Record& f) { record += f.unit; combo.clear(); for (auto& [u, v] : f.versions) combo += u + v; CHECK_EQ(combo, want); });
        std::string got, slots, cleared; bool keepLeft = false;
        for (int i : r.cleared) cleared += kFake[i].id;
        for (auto& row : kFake) { got += Read(tmp / row.folder / "v"); slots += Read(tmp / row.rollback / "v"); keepLeft |= fs::exists(tmp / (std::string(row.rollback) + ".new")) || fs::exists(tmp / pm::install_root::kMovingJsonA); }
        // each row: outcome, the folders on disk, the rollback slots, the record, which checks ran, the records cleared; no half slot and no journal left
        const bool ok = r.outcome == k.out && (k.out != Outcome::Done || r.unit == std::string(k.fail).substr(0, 1) || isupper(*k.fail)) && got == k.disk && slots == k.slots && record == k.record && chk.after == k.checked && cleared == k.cleared && !keepLeft;
        CHECK_EQ(std::string(ok ? "" : k.label) + (ok ? "" : " got " + got + "/" + slots + "/" + record + "/" + chk.after + "/" + cleared), std::string());
        CHECK_EQ(chk.began, std::string(k.before));
        if (k.out == Outcome::Restage) for (const char* u = k.staged; *u; u++) CHECK_MSG(fs::exists(tmp / "staging" / std::string(1, *u)) == (*u != 'b'), "the damaged package goes, the whole ones wait: %c", *u);
    }
    // the exchange (mover.h) under a power cut after EVERY single change of the disk, and the next start. Old units hold v and x, new ones v and y/z;
    // the user has mine/a.conf beside them and a y/z of his own, which lies where a new file goes
    {
        const auto hashOf = [](const char* text) { return std::to_string(std::hash<std::string>{}(text)); }; const std::string hash2 = hashOf("2");
        std::map<std::string, std::pair<bool, bool>> marks;   // moving, trying: what a loader reads
        const auto gen = [&](const std::string& folder, bool slot = false) -> std::string {   // which whole set lies there; "?" = a mixed one, or a file of the user's is not where it belongs
            std::map<std::string, std::string> have; for (auto& f : FilesBelow(tmp / folder)) have[Slashed(f)] = Read(tmp / folder / f);
            if (!slot) {
                const std::string own = have.count("y/z.yours") ? "y/z.yours" : "y/z";
                if (have["mine/a.conf"] != "u" || have[own] != "u") return "?";
                have.erase("mine/a.conf"); have.erase(own);
            }
            using M = std::map<std::string, std::string>;
            return have.empty() ? "-" : have == M{ { "v", "0" } } ? "0" : have == M{ { "v", "1" }, { "x", "1" } } ? "1" : have == M{ { "v", "2" }, { "y/z", "2" } } ? "2" : "?"; };
        const auto gens = [&](bool slots) { std::string s; for (auto& r : kFake) s += gen(slots ? r.rollback : r.folder, slots); return s; };
        std::string tried;   // the marks while the checks run: the self-test loads the core through the players' own loader, which refuses a part that is moving
        std::vector<Staged> st;
        const auto fresh = [&] {
            std::error_code e; fs::remove_all(tmp, e); marks.clear(); st.clear();
            for (auto& r : kFake) {
                Put(tmp / r.folder / "v", "1"); Put(tmp / r.folder / "x", "1"); Put(tmp / r.rollback / "v", "0"); Put(tmp / r.folder / "mine" / "a.conf", "u"); Put(tmp / r.folder / "y" / "z", "u");
                const fs::path s = tmp / "staging" / r.id; Put(s / "v", "2"); Put(s / "y" / "z", "2");
                st.push_back({ IndexOf(rows, r.id), "2", s, { { "v", hash2 }, { fs::path("y") / "z", hash2 } } });
            } };
        const auto there = [&](const Row& r) { Installed in{ true, "1" }; const bool two = Read(tmp / r.folder / "v") == "2"; in.version = two ? "2" : "1"; in.files = { { "v", hashOf(in.version.c_str()) }, two ? OwnFile{ fs::path("y") / "z", hash2 } : OwnFile{ "x", hashOf("1") } }; return in; };
        for (const bool unsure : { false, true }) {   // a check without a verdict: the same goes back, nothing is recorded, and what went back lies ready for the next try
            fresh(); DiskFs disk; FakeChecks chk; chk.fail = "b"; chk.unsure = unsure; int records = 0;
            const ApplyResult r = Apply(rows, tmp, st, there, disk, chk, [&](const Record&) { ++records; });
            CHECK_EQ(gens(false) + (r.outcome == Outcome::RolledBack ? " back" : "") + (r.later ? " later " : " ") + std::to_string(records) + " " + Read(tmp / "staging" / "b" / "v"), std::string(unsure ? "1112 back later 0 2" : "1112 back 2 2"));
        }
        // a check that its clock ended: no verdict that day, more time on the next, and a verdict where that is not enough either
        // back refused: a player opens the new files while they are tried. The evening is written all the same, and the next start ends the exchange
        const struct { const char* label; int needs, before; bool both, held; const char* want; const char* fail = "b"; } clocks[] = {
            { "slow, the first evening", 2, 0, false, false, "1112 back later noted a2b2 0 refused 0 untested 0 its self-test did not end in time" }, { "slow, the second: it gets through", 2, 1, false, false, "2222 noted  0 refused 0 untested 0 " },
            { "it hangs, the first evening", 99, 0, false, false, "1112 back later noted a2b2 0 refused 0 untested 0 its self-test did not end in time" }, { "it hangs, the second: held", 99, 1, false, false, "1112 back noted a2b2 2 refused 2 untested 0 its self-test did not end in time, on 2 days" },
            { "the installed one's was cut too, the first evening", 99, 0, true, false, "1112 back later noted a2b2 0 refused 0 untested 0 its self-test did not end in time" }, { "the installed one's too, the second: in, and said so", 99, 1, true, false, "2222 noted a2b2 0 refused 0 untested 1 " },
            { "back refused, the first evening", 99, 0, false, true, "2222 held later noted a2b2 0 refused 0 untested 0 its self-test did not end in time; then 1112" }, { "back refused, the second", 99, 1, false, true, "2222 held noted a2b2 2 refused 2 untested 0 its self-test did not end in time, on 2 days; then 1112" },
            { "in for the installed one's sake, and then back with c: the version before is there, and nothing is said of it", 99, 1, true, false, "1112 back noted a2b2a2b2c2 3 refused 3 untested 0 its self-test did not end in time, on 2 days", "bc" } };
        for (const auto& c : clocks) {
            fresh(); DiskFs disk; FakeChecks chk; chk.fail = c.fail; chk.needs = c.needs; chk.bothCut = c.both; chk.evenings["b"] = c.before; int records = 0; if (c.held) chk.at = [&] { disk.held = "b"; };
            const ApplyResult r = Apply(rows, tmp, st, there, disk, chk, [&](const Record&) { ++records; });
            std::string got = gens(false) + (r.outcome == Outcome::RolledBack ? " back" : r.outcome == Outcome::Held ? " held" : "") + (r.later ? " later" : "") + " noted " + chk.noted + " " + std::to_string(records) + " refused " + std::to_string(r.refused.size()) + " untested " + std::to_string(r.untested.size()) + " " + r.why;
            if (c.held) { disk.held.clear(); FakeChecks next; Apply(rows, tmp, {}, there, disk, next, [](const Record&) {}); got += "; then " + gens(false); }
            CHECK_EQ(std::string(c.label) + ": " + got, std::string(c.label) + ": " + c.want);
        }
        // somebody else has the graphics card (Checks::Card): a's and b's checks use it and c needs b, so a, b and c wait and d goes in; nothing of theirs moves, nothing is written against them
        const struct { const char* label; const char* staged; bool card, taken, together; const char* held; const char* want; } cards[] = {
            { "free", "abcd", true, false, false, "", "2222 asked 1 waits 0 began abc" }, { "busy: what needs no card goes in", "abcd", false, false, false, "", "1112 card asked 1 waits 3 began " }, { "Setup's: all or none", "abcd", false, false, true, "", "1111 held card asked 1 waits 4 began " },
            { "busy, and nothing needs it", "d", false, false, false, "", "1112 asked 0 waits 0 began " }, { "taken before anything moved", "abcd", true, true, false, "", "1111 held card asked 1 waits 4 began a" }, { "a player holds them: the card is not asked", "abc", false, false, false, "b", "1111 held asked 0 waits 3 began " } };
        for (const auto& c : cards) {
            fresh(); std::erase_if(st, [&](const Staged& s) { return !strchr(c.staged, *rows[s.row].id); }); DiskFs disk; disk.held = c.held; FakeChecks chk; chk.card = c.card; chk.taken = c.taken; int records = 0;
            const ApplyResult r = Apply(rows, tmp, st, there, disk, chk, [&](const Record&) { ++records; }, [](const auto&, bool, auto) { return true; }, c.together);
            CHECK_EQ(std::string(c.label) + ": " + gens(false) + (r.outcome == Outcome::Held ? " held" : "") + (r.card ? " card" : "") + " asked " + std::to_string(chk.cards) + " waits " + std::to_string(r.waits.size()) + " began " + chk.began + (records || !chk.noted.empty() || !r.refused.empty() ? " AGAINST" : ""), std::string(c.label) + ": " + c.want);
            FakeChecks next; disk.held.clear(); Apply(rows, tmp, [&] { std::vector<Staged> left; for (const Staged& s : st) if (fs::exists(s.dir)) left.push_back(s); return left; }(), there, disk, next, [&](const Record&) { ++records; }); CHECK_EQ(std::string(c.label) + ", then free: " + gens(false), std::string(c.label) + ", then free: " + (*c.staged == 'd' ? "1112" : std::string(c.staged) == "abc" ? "2221" : "2222"));
        }
        // a maker's part p that the new core runs on goes with it in one exchange: p is new exactly where b is, whatever b's check says and wherever the PC goes off; the older p is kept once
        for (const char* fail : { "", "b", "c" }) {
            const std::string want = !*fail ? "2222 2 1" : "1112 1 0"; int k = 0; std::string wrong;
            for (bool whole = false; !whole; k++) {
                fresh(); Put(tmp / "p" / "v", "1"); Put(tmp / "previous" / "p" / "v", "0"); Put(tmp / "staging" / "p" / "v", "2"); DiskFs disk; disk.left = k; whole = true;
                const auto go = [&](DiskFs& d, std::vector<Staged> what) { FakeChecks chk; chk.fail = fail; return Apply(rows, tmp, std::move(what), there, d, chk, [](const Record&) {}, [&](const auto&, bool, auto) { d.Step(); return true; }, false,
                    [&](std::vector<Leg>& legs) { legs.push_back({ "p", "2", "p", "previous/p", "staging/p", { "p" }, { { "v", hashOf("2"), {} } }, { "v" } }); return std::string(); }); };
                try { go(disk, st); } catch (const Cut&) { whole = false; }
                DiskFs next; if (fs::exists(tmp / pm::install_root::kMovingJsonA)) go(next, {});
                if (!whole && gens(false) == "1111" && fs::exists(tmp / "staging" / "b" / "v")) go(next, st);
                const std::string p = Read(tmp / "p" / "v"); const bool one = (Read(tmp / "b" / "v") == "2") == (p == "2");
                if (!one || gens(false) + " " + p + " " + Read(tmp / "previous" / "p" / "v") != want) wrong += std::to_string(k) + ": " + gens(false) + " " + p + " " + Read(tmp / "previous" / "p" / "v") + " | ";
            }
            CHECK_MSG(wrong.empty() && k > 20, "a part along, '%s' fails, %d breaks, want %s: %s", fail, k - 1, want.c_str(), wrong.c_str());
        }
        {   // it cannot be brought now: nothing moves; no core in the exchange: nobody asks for it
            fresh(); DiskFs d; FakeChecks chk; int asked = 0; const auto no = [&](std::vector<Leg>&) { ++asked; return std::string("no network"); }; const ApplyResult r = Apply(rows, tmp, st, there, d, chk, [](const Record&) {}, [](const auto&, bool, auto) { return true; }, false, no);
            const std::string first = gens(false) + " " + r.why; FakeChecks more; Apply(rows, tmp, { st[3] }, there, d, more, [](const Record&) {}, [](const auto&, bool, auto) { return true; }, false, no); CHECK_EQ(first + ", " + gens(false) + " " + std::to_string(asked), std::string("1111 no network, 1112 1"));
        }
        const auto run = [&](DiskFs& disk, const char* fail, std::vector<Staged> what, bool together = false, bool written = true) {
            FakeChecks chk; chk.fail = fail; chk.at = [&] { std::string m; for (auto& [id, x] : marks) m += id + (x.first ? "m" : "") + (x.second ? "t" : ""); tried += tried.empty() || !tried.ends_with(m) ? m : ""; };
            return Apply(rows, tmp, std::move(what), there, disk, chk, [](const Record&) {},
                         [&](const std::vector<std::string>& ids, bool moving, std::optional<bool> trying) { disk.Step(); if (written) for (auto& i : ids) marks[i] = { moving, trying.value_or(marks[i].second) }; return written; }, together); };
        const auto clean = [&] { std::string s = fs::exists(tmp / pm::install_root::kMovingJsonA) ? "journal " : ""; for (auto& r : kFake) if (fs::exists(tmp / (std::string(r.rollback) + ".new"))) s += std::string(r.id) + ".new "; for (auto& [id, m] : marks) if (m.first) s += id + " moving "; return s; };
        const struct { const char* label; const char* fail; const char* disk; const char* slots; } cuts[] = {
            { "broken off, all pass: all new", "", "2222", "1111" },
            { "broken off, c's check fails: a b c as they were, d new", "c", "1112", "0001" } };
        for (auto& c : cuts) {
            int k = 0, moves = 0; std::string wrong;
            for (bool whole = false; !whole; k++) {
                fresh(); DiskFs disk; disk.left = k; whole = true;
                try { run(disk, c.fail, st); } catch (const Cut&) { whole = false; }
                moves = disk.moves;
                // a player that starts now: what is not marked is a whole unit; where nothing fails, all of one set
                std::string loads; for (auto& r : kFake) if (!marks[r.id].first) loads += gen(r.folder);
                const bool mixed = loads.find('?') != loads.npos || (!*c.fail && loads.find_first_not_of(loads.empty() ? '1' : loads[0]) != loads.npos);
                DiskFs next;   // the next start: what broke off first, then what still waits
                if (fs::exists(tmp / pm::install_root::kMovingJsonA)) run(next, c.fail, {});
                if (!whole && gens(false) == "1111" && fs::exists(st[0].dir / "v") && !*c.fail) run(next, c.fail, st);
                if (!whole && *c.fail && gens(false) == "1111") run(next, c.fail, st);
                if (mixed || gens(false) != c.disk || gens(true) != c.slots || !clean().empty()) wrong += std::to_string(k) + ": loads " + loads + ", ends " + gens(false) + "/" + gens(true) + " " + clean() + "| ";
            }
            std::printf("update: %s: cut after each of %d changes\n", c.label, k - 1);
            CHECK_EQ(wrong.empty() && moves >= 20 && k > moves ? std::string() : std::string(c.label) + " -> " + std::to_string(k) + " " + wrong, std::string());
        }
        const auto said = [&](const ApplyResult& r) { std::string w; for (int i : r.waits) w += rows[i].id; return std::to_string(int(r.outcome)) + " " + gens(false) + " " + w + " " + r.waitsFor.who + (clean().empty() ? "" : " left " + clean()); };
        {
            fresh(); DiskFs d; run(d, "", st); std::vector<Staged> was; for (auto& r : kFake) if (*r.id != 'a') was.push_back({ IndexOf(rows, r.id), "1", tmp / r.rollback, {} });
            const std::string back = said(run(d, "", was)); CHECK_EQ("going back later: " + back + "/" + gens(true), "going back later: 0 2111  /1222");   // (a stays: its fake check takes version 2 only)
        }
        // a's new version fails; b requires it; d requires nothing but speaks what a gives, in its new version this age alone, or the one before too
        for (const auto& [label, oldest, want] : { std::tuple{ "the new d needs the new a", 2, "3 1111 " }, { "the new d takes the older a", 1, "3 1112 " } }) {
            fresh(); DiskFs d; FakeChecks chk; chk.fail = "a"; const ApplyResult r = Apply(rows, tmp, { st[0], st[1], st[3] }, [&, oldest = oldest](const Row& u) {
                Installed in = there(u); const int age = in.version == "2" ? 2 : 1; if (*u.id == 'a' || *u.id == 'd') in.part.speaks["i"] = { age == 2 && *u.id == 'd' ? oldest : age, age }; if (*u.id == 'a') in.part.gives = { "i" }; return in; }, d, chk, [](const Record&) {});
            CHECK_EQ(std::string(label) + ": " + said(r), std::string(label) + ": " + want + " ");
        }
        {   // two updates in a row: the older slot goes, and nothing of the user's was in it
            fresh(); DiskFs d; run(d, "", st);
            for (const Staged& s : st) { Put(s.dir / "v", "2"); Put(s.dir / "y" / "z", "2"); }
            const std::string twice = said(run(d, "", st)); CHECK_EQ("two in a row: " + twice + "/" + gens(true), "two in a row: 0 2222  /2222");
        }
        {   // what leaves one part's folder, twice: label, what lies there, what its list names (c! = with other bytes; "" = it has no list), what comes | the folder, the slot, said to stay
            const struct { const char* label; const char* have; const char* list; const char* comes; const char* ends; const char* slot; const char* stays; } parts[] = {
                { "the user's files beside", "a.dll=1 mine.conf=u sub/mine.lua=u", "a.dll", "a.dll", "a.dll=3 mine.conf=u sub/mine.lua=u ", "a.dll=2 ", "" },
                { "the user's file in the way", "a.dll=1 b.conf=u", "a.dll", "a.dll b.conf", "a.dll=3 b.conf=3 b.conf.yours=u ", "a.dll=2 b.conf=2 ", "b.conf.yours" },
                { "and that name is taken too", "a.dll=1 b.conf=u b.conf.yours=w", "a.dll", "a.dll b.conf", "a.dll=3 b.conf=3 b.conf.yours=w b.conf.yours2=u ", "a.dll=2 b.conf=2 ", "b.conf.yours2" },
                { "a text of ours the user changed", "a.dll=1 c.conf=u", "a.dll c.conf!", "a.dll c.conf", "a.dll=3 c.conf=3 c.conf.yours=u ", "a.dll=2 c.conf=2 ", "c.conf.yours" },
                { "a program of ours that is damaged", "a.dll=u", "a.dll!", "a.dll", "a.dll=3 ", "a.dll=2 ", "" },
                { "a file the new version lacks", "a.dll=1 old.dll=1 old.conf=1", "a.dll old.dll old.conf", "a.dll", "a.dll=3 ", "a.dll=2 ", "" },
                { "no list at all", "a.dll=1 old.dll=1 mine.conf=u", "", "a.dll", "a.dll=3 a.dll.yours=1 mine.conf=u old.dll=1 ", "a.dll=2 ", "a.dll.yours mine.conf old.dll" } };
            const Row& d = rows[IndexOf(rows, "d")]; const fs::path at = tmp / d.folder, in = tmp / "staging" / "d";
            const auto words = [](const char* text) { std::vector<std::string> l; std::istringstream i(text); for (std::string w; i >> w;) l.push_back(w); return l; };
            const auto tree = [&](const fs::path& dir) { std::map<std::string, std::string> m; for (auto& f : FilesBelow(dir)) m[Slashed(f)] = Read(dir / f); std::string s; for (auto& [f, v] : m) s += f + "=" + v + " "; return s; };
            for (auto& c : parts) {
                std::error_code e; fs::remove_all(tmp, e); std::vector<OwnFile> list; std::string stays;
                for (auto& w : words(c.have)) Put(at / w.substr(0, w.find('=')), w.substr(w.find('=') + 1));
                for (auto w : words(c.list)) { const bool other = w.back() == '!'; if (other) w.pop_back(); list.push_back({ w, other ? hashOf("1") : "" }); }
                for (const char* v : { "2", "3" }) {
                    Staged s{ IndexOf(rows, "d"), v, in, {} }; for (auto& w : words(c.comes)) { Put(in / w, v); s.files.push_back({ w, hashOf(v) }); }
                    DiskFs disk; FakeChecks chk; const ApplyResult r = Apply(rows, tmp, { s }, [&](const Row&) { Installed i{ true, "1" }; i.files = list; return i; }, disk, chk, [](const Record&) {});
                    if (*v == '2') for (auto& y : r.yours) stays += (stays.empty() ? "" : " ") + y.substr(std::string(d.folder).size() + 1);
                    list.clear(); for (auto& w : words(c.comes)) list.push_back({ w, hashOf(v) });
                }
                CHECK_EQ(std::string(c.label) + ": " + tree(at) + "| " + tree(tmp / d.rollback) + "| " + stays, std::string(c.label) + ": " + c.ends + "| " + c.slot + "| " + c.stays);
            }
        }
        { fresh(); DiskFs d; tried.clear(); run(d, "", st); CHECK_EQ("the checks find the new units on trial, none moving: " + tried, "the checks find the new units on trial, none moving: atbtctdt"); }
        { fresh(); DiskFs d; d.held = "b"; CHECK_EQ("b held: " + said(run(d, "", st)), "b held: 0 1112 abc player (pid 7)"); }   // it holds a, which it requires; c requires it; d goes in at once
        const std::string allHeld = std::to_string(int(Outcome::Held)) + " 1111 abcd player (pid 7)";
        { fresh(); DiskFs d; d.held = "d"; CHECK_EQ("d held, all or none: " + said(run(d, "", st, true)), "d held, all or none: " + allHeld); }
        { fresh(); DiskFs d; d.held = "c"; d.quiet = 1; CHECK_EQ("a player that starts between: " + said(run(d, "", st)), "a player that starts between: " + allHeld); }   // asked once before; then the mark stands
        { fresh(); DiskFs d; d.full = true; CHECK_EQ("a full disk: " + said(run(d, "", st)), "a full disk: 1 1111  "); }
        { fresh(); DiskFs d; CHECK_EQ("no mark, no move: " + said(run(d, "", st, false, false)) + std::to_string(d.moves), "no mark, no move: 1 1111  0"); }
        { fresh(); DiskFs d; d.left = 12; try { run(d, "", st); } catch (const Cut&) {} fs::remove_all(tmp / "staging"); DiskFs n; CHECK_EQ("broken off and what was staged is gone: all old: " + said(run(n, "", {})), "broken off and what was staged is gone: all old: 1 1111  "); }
    }
    // the one file test: a file is no folder, a folder no file, a missing name neither
    Put(tmp / "file" / "f.txt", "1"); const std::wstring dir = (tmp / "file").wstring(), file = dir + L"\\f.txt", none = dir + L"\\g.txt";
    CHECK(pm::FileExists(file) && !pm::FileExists(dir) && !pm::FileExists(none) && pm::DirExists(dir) && !pm::DirExists(file) && !pm::DirExists(none));
    std::error_code ec; fs::remove_all(tmp, ec);

    // plan: d = if-present + experimental by default
    std::map<std::string, Installed> have = { { "a", { true, "1", "pa" } }, { "b", { true, "1", "mb" } }, { "c", { true, "1", "mc" } } };
    auto in = [&](const Row& r) { auto it = have.find(r.id); return it == have.end() ? Installed{} : it->second; };
    auto plan = [&](std::vector<Entry> rel) { std::string s; for (auto& c : Plan(rows, rel, in).changes) s += std::string(rows[c.row].id) + (c.experimental ? "*" : ""); return s; };
    // newer -> change; same version, other identity -> change; same + same -> none; older -> none
    CHECK_EQ(plan({ { "b", "2", "x" }, { "c", "1", "other" }, { "a", "1", "pa" } }), std::string("bc"));
    CHECK_EQ(plan({ { "b", "0" }, { "c", "1", "MC" } }), std::string(""));   // older; identity compared case-insensitively
    // if-present: d missing -> skipped; present -> planned; experimental from the row unless the entry says
    CHECK_EQ(plan({ { "d", "2" } }), std::string(""));
    have["d"] = { true, "1" };
    CHECK_EQ(plan({ { "d", "2" } }) + plan({ { "d", "2", "", 0 }, { "b", "2", "", 1 } }), std::string("d*b*d"));
    // installed files bad at the same version -> reinstalled
    have["c"].filesOk = false;
    CHECK_EQ(plan({ { "c", "1" } }), std::string("c"));
    // failure records keyed on the combination: the same combination offered again -> held, what it does not name moves when it fits; one blamed unit newer -> tried again
    const std::vector<Record> rec = { { "a", { { "a", "2" }, { "c", "2" } } }, { "c", { { "a", "2" }, { "c", "2" } } } };
    auto held = [&](std::vector<Entry> rel) { auto p = Plan(rows, rel, in, rec); return std::to_string(p.changes.size()) + "/" + std::to_string(p.held.size()); };
    CHECK_EQ(held({ { "a", "2" }, { "b", "2" }, { "c", "2" } }) + " " + held({ { "a", "2" }, { "b", "2" }, { "c", "3" } }), std::string("1/2 3/0"));
    // a held built unit holds nothing by itself: c, which requires b, moves when it fits the b that stays
    CHECK_EQ([&] { const auto p = Plan(rows, { { "b", "2" }, { "c", "2" } }, in, { { "b", { { "b", "2" } } } }); return std::to_string(p.changes.size()) + "/" + std::to_string(p.held.size()); }(), std::string("1/1"));
    // the contract: b gives an interface that c and d speak, and knows a file of a. A part: its range (0 = says nothing), b's tie's hash, a's files
    const auto part = [](int oldest, int now, bool gives = false, const char* knows = "", std::map<std::string, std::string> files = {}, std::vector<std::string> cards = {}) {
        Part p; if (now) p.speaks["i"] = { oldest, now }; if (gives) p.gives = { "i" };
        if (*knows) p.knows = { { "frame generation", "a/x.dll", knows, cards } };
        p.files = std::move(files); return p; };
    const auto why = [&](const Part& x, const Part& y, const char* card) { return Fits(x, y, card).empty() ? "fits" : "waits"; };
    struct Pair { const char* label; Part x, y; const char* card; const char* want; };
    const Part x1 = part(0, 0, false, "", { { "a/x.dll", "H1" } }), x2 = part(0, 0, false, "", { { "a/x.dll", "H2" } });
    Part both = part(0, 0, false, "H2"); both.knows[0].also = { "h1" };
    const Pair pairs[] = {
        { "the same age fits", part(3, 3), part(3, 3, true), "", "fits" },
        { "an older part with a newer giver fits", part(2, 2), part(2, 3, true), "", "fits" },
        { "a newer part with an older giver that it still takes fits", part(1, 3), part(1, 2, true), "", "fits" },
        { "a range that ended does not fit", part(1, 2), part(3, 3, true), "", "waits" },
        { "a broken range fits nothing", part(4, 3), part(3, 4, true), "", "waits" },
        { "two parts that only speak it never meet", part(1, 1), part(3, 3), "", "fits" },
        { "another interface is none of theirs", part(0, 0), part(3, 3, true), "", "fits" },
        { "a known file fits", part(0, 0, false, "h1"), x1, "RTX 50", "fits" },
        { "another version of a known file does not", part(0, 0, false, "H1"), x2, "RTX 50", "waits" },
        { "and from the other side", x2, part(0, 0, false, "H1"), "RTX 50", "waits" },
        { "a card without the tie takes any version", part(0, 0, false, "H1", {}, { "RTX 40" }), x2, "RTX 50", "fits" },
        { "a card that is not known has every tie", part(0, 0, false, "H1", {}, { "RTX 40" }), x2, "", "waits" },
        { "a file that nobody brings ties nothing", part(0, 0, false, "H1"), part(0, 0), "", "fits" },
        { "a part that knows two builds takes the one", both, x1, "RTX 50", "fits" },
        { "and the other", x2, both, "RTX 50", "fits" },
        { "and no third", both, part(0, 0, false, "", { { "a/x.dll", "H3" } }), "RTX 50", "waits" },
    };
    for (const Pair& k : pairs) CHECK_EQ(std::string(k.label) + ": " + why(k.x, k.y, k.card), std::string(k.label) + ": " + k.want);
    // one part moves alone: what is here (a b c, d where it is named), what is offered | what moves (a file that stays after "-"), what waits
    struct Move { const char* label; Part a, b, c; std::vector<std::pair<const char*, Part>> offer; const char* card; const char* want; };
    const std::map<std::string, std::string> f1 = { { "a/x.dll", "H1" }, { "a/y.dll", "H1" }, { "a/z.dll", "H1" } }, f2 = { { "a/x.dll", "H2" }, { "a/y.dll", "H2" }, { "a/z.dll", "H2" } };
    Part pair1 = part(0, 0, false, "", f1), pair2 = part(0, 0, false, "", f2); pair1.together = pair2.together = { { "a/x.dll", "a/y.dll" } };
    const Move moves[] = {
        { "c alone, b takes both ages", {}, part(1, 3, true), part(1, 1), { { "c", part(2, 3) } }, "", "c|" },
        { "c needs a newer b that is not offered: c waits", {}, part(1, 1, true), part(1, 1), { { "c", part(2, 2) } }, "", "|c" },
        { "the newer b comes with it: both", {}, part(1, 1, true), part(1, 1), { { "b", part(2, 2, true) }, { "c", part(2, 2) } }, "", "bc|" },
        { "b dropped the age of the installed c, no newer c: b waits", {}, part(1, 1, true), part(1, 1), { { "b", part(2, 2, true) } }, "", "|b" },
        { "a known file stays on its card, the rest of a moves", part(0, 0, false, "", f1), part(0, 0, false, "H1", {}, { "RTX 50" }), {}, { { "a", part(0, 0, false, "", f2) } }, "RTX 50", "a-a/x.dll|" },
        { "on another card all of a moves", part(0, 0, false, "", f1), part(0, 0, false, "H1", {}, { "RTX 50" }), {}, { { "a", part(0, 0, false, "", f2) } }, "RTX 40", "a|" },
        { "a file that belongs with it stays too", pair1, part(0, 0, false, "H1"), {}, { { "a", pair2 } }, "", "a-a/x.dll-a/y.dll|" },
        { "a b that knows both builds holds nothing", part(0, 0, false, "", f1), both, {}, { { "a", part(0, 0, false, "", f2) } }, "", "a|" },
        { "the b that knows the new file brings it: all of a moves", part(0, 0, false, "", f1), part(0, 0, false, "H1"), {}, { { "a", part(0, 0, false, "", f2) }, { "b", part(0, 0, false, "H2") } }, "", "ab|" },
        { "a list that does not name the known file does not move it", part(0, 0, false, "", { { "a/x.dll", "H1" } }), part(0, 0, false, "H1"), {}, { { "a", {} } }, "", "|a" },
    };
    for (const Move& k : moves) {
        const Part* now[] = { &k.a, &k.b, &k.c };
        std::vector<Entry> rel; for (const auto& [id, p] : k.offer) rel.push_back({ id, "2", "", -1, p });
        const PlanResult p = Plan(rows, rel, [&](const Row& r) { return r.id[0] == 'd' ? Installed{} : Installed{ true, "1", "", true, *now[r.id[0] - 'a'] }; }, {}, k.card);
        std::string got; for (const Change& c : p.changes) { got += rows[c.row].id; for (const auto& f : c.stay) got += "-" + f; }
        got += "|"; for (const Wait& w : p.waits) got += std::string(rows[w.row].id) + (w.why.find(std::string(rows[w.row].id) + " waits: ") == 0 ? "" : "?");
        CHECK_EQ(std::string(k.label) + ": " + got, std::string(k.label) + ": " + k.want);
    }

    // Superseded: a waiting unit Setup's own carry the same or a newer version of goes; an older one or one they lack stays
    // (Setup's keep-or-take is Plan's Verdicts, covered by the plan rows above)
    CHECK_EQ(Superseded({ { "b", "2" }, { "c", "3" }, { "d", "1" }, { "a", "1" } }, { { "b", "2" }, { "c", "2" }, { "a", "4" } }), (std::vector<int>{ 0, 3 }));
    // a run that could not fetch a part never ends as done; without one, and for every other word and code, nothing changes
    CHECK_EQ(LateExit(0, true) * 1000 + LateExit(2, true) * 100 + LateExit(0, false) * 10 + LateExit(1, false), 1201);   // a failed part is never exit 0
    const std::wstring words = std::wstring(LateStatus(L"UpToDate", true)) + L" " + LateStatus(L"Downloaded", true) + L" " + LateStatus(L"UpToDate", false);
    CHECK(words == L"Error Downloaded UpToDate");   // nor up to date
    CHECK(AppsKey(pm::names::kRegRoot) == pm::names::kUninstallKey && AppsKey(L"Software\\PushMPC-Sandbox") == L"Software\\PushMPC-Sandbox\\Apps");   // and so is its entry among Windows' apps
    CHECK_EQ(std::string("the logon task: ") + (OwnsTask(pm::names::kRegRoot) ? "the real install's" : "nobody's") + (OwnsTask(L"Software\\PushMPC-Sandbox") ? ", a redirected run touches it" : ", a redirected run leaves it"), std::string("the logon task: the real install's, a redirected run leaves it"));
    // CompareVersions: one total order (ascending list, every pair), equal pairs, the runtime's vendor is not a version
    const char* up[] = { "0.6.0-beta.1", "0.6.0", "2.0.0", "2.0.0w", "2.0.0X", "2.0.1", "2.0.1+veyra2.2.4", "v2.0.1+veyra2.2.5", "10.0.0" };
    std::string bad;
    for (int i = 0; i < 9; i++) for (int j = 0; j < 9; j++) { const int c = CompareVersions(up[i], up[j]); if ((c > 0) - (c < 0) != (i > j) - (i < j)) bad += std::string(up[i]) + "?" + up[j] + " "; }
    if (CompareVersions("2.0", "v2.0.0") || CompareVersions("veyra-2.2.4-nvidia", "veyra-2.2.4-amd") || CompareVersions("veyra-2.2.4-nvidia", "veyra-2.2.5-amd") >= 0) bad += "equal pairs";
    CHECK_EQ(bad, std::string());

    // the Auto tick's ask never waits for the launch (S5b: two launches on the Auto thread took 6.8 s / 10 s, the plan went stale and the
    // rate on screen changed); a private registry key. Order decides (had the launch ended when the ask returned?); the time is printed.
    const pm::test::OwnRoot own(L"upd"); const std::wstring key = own.root + L"\\Update";
    g_go = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const auto t0 = std::chrono::steady_clock::now();
    static pm::AutoAsks player, next;   // two processes
    const bool asked = pm::RequestAutoUpdate(player, key, Done, SlowStart); const bool ended = g_left;
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    const bool second = pm::RequestAutoUpdate(player, key, Done, SlowStart);   // while the first is in flight: refused
    std::printf("update: the ask returned after %.1f ms; the launch had %s\n", ms, ended ? "ENDED (the ask waited for it)" : "not ended");
    SetEvent(g_go);
    CHECK(asked && !ended);
    CHECK(!second);
    CHECK(DonesReach(1) && g_starts == 1 && g_launched == 1);
    CHECK(!pm::RequestAutoUpdate(player, key, Done, SlowStart) && g_starts == 1);   // its next video asks nothing, the next player's first one does: what is loaded goes in at every start
    CHECK(pm::RequestAutoUpdate(next, key, Done, SlowStart) && DonesReach(2) && g_starts == 2 && g_launched == 2);
    // S6a: every other launch (About page buttons, route recheck) goes through PostLaunch: the post returns before a slow job ends
    ResetEvent(g_go); g_left = false; const int s0 = g_starts, d0 = g_dones;
    const bool posted = pm::PostLaunch([] { Done(SlowStart(L"--check"), 0); }); const bool left = g_left;
    SetEvent(g_go);
    CHECK(posted && !left);
    CHECK(DonesReach(d0 + 1) && g_starts == s0 + 1);
    CloseHandle(g_go);
}
