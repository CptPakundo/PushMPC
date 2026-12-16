// Module "update": contract check of the update loop (logic/update/update.h) on a temp folder: a fake unit list
// a <- b <- c (b requires a, c requires b) + d (alone); no download, no registry, no install folder. One table of
// apply cases, asserted on the folder contents on disk; then the plan rules.
#include "logic_test.h"
#include "../../logic/update/trial.h"
#include "../../logic/update/update.h"
#include <atomic>
#include <chrono>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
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
    std::string Holders(const fs::path& p) override { return p.filename() == held && asked++ >= quiet ? "player (pid 7)" : ""; }
};
struct FakeChecks : Checks {
    std::function<void()> at;   // what a check finds when it runs
    std::string fail; std::string before, after;   // fail: "b" fails b's check, "B" = b's check does not count; a is judged where it is staged, "a+" = later, "a+b" = and b's check fails
    void Before(const Row& r) override { before += r.id; }
    std::optional<std::string> Staged(const Row& r, const fs::path& dir) override { if (*r.id != 'a') return {}; return Read(dir / "v") == "2" ? After(r) : "not the staged folder"; }
    std::optional<std::string> After(const Row& r) override { if (at) at(); after += r.id; later = fail.find(r.id + std::string("+")) != std::string::npos; if (fail.find(r.id) != std::string::npos) return "fails"; if (!fail.empty() && fail[0] == (r.id[0] & ~32)) return {}; return ""; }
};
struct Case { const char* label; const char* staged; const char* fail; bool badHash, fresh; Outcome out; const char* disk; const char* slots; const char* record; const char* before; const char* checked; const char* cleared; const char* broken = ""; };
// the automatic check's ask (platform/os/updater_launch.h) with a slow fake launch: it waits for g_go (2 s at most), never starts a process
HANDLE g_go = nullptr; std::atomic<int> g_starts{ 0 }, g_dones{ 0 }, g_launched{ 0 }; std::atomic<bool> g_left{ false };
bool SlowStart(const wchar_t* arg) { ++g_starts; WaitForSingleObject(g_go, 2000); g_left = true; return wcscmp(arg, L"--auto") == 0; }
void Done(bool launched, double) { g_launched += launched; ++g_dones; }
bool DonesReach(int n) { for (int i = 0; i < 500 && g_dones < n; ++i) Sleep(10); return g_dones >= n; }
}  // namespace

LOGIC_MODULE(update_trial) {   // an update may not take a working method away: each method for itself, before and after
    const auto report = [](const char* vfg, const char* vsr) { return std::string("{\"tests\": 528, \"methods\": \"pass; 1 of 2\", \"methods.p/vfg\": \"") + vfg + "\", \"methods.p/vsr\": \"" + vsr + "\"}"; };
    const std::string both = report("pass; 2.2", "pass; 2.2"), cut = both.substr(0, both.size() - 9);
    const struct { const char* label; std::string before, after, lost; } rows[] = {
        { "as before", both, both, "" },
        { "one refused, another passes", both, report("refused; it did not start", "pass; 2.3"), "p/vfg no longer works (refused; it did not start)" },
        { "its files are gone", both, report("none; not installed", "pass; 2.3"), "p/vfg no longer works (none; not installed)" },
        { "never passed here", report("refused; it did not start", "pass; 2.2"), both, "" },
        { "never passed here, says another word", report("none; not for this card", "pass; 2.2"), report("refused; it did not start", "pass; 2.3"), "" },
        { "the new trial crashed or ran out of time", both, cut, "p/vfg no longer works (its trial did not end); p/vsr no longer works (its trial did not end)" },
        { "the installed one ran out of time too", "", "", "" },
        { "a part that was not there", "", both, "" },
        { "a new method beside the old ones", both, "{\"methods.p/new\": \"refused; x\", \"methods.p/vfg\": \"pass\", \"methods.p/vsr\": \"pass\"}", "" },
    };
    for (const auto& r : rows) CHECK_EQ(std::string(r.label) + ": " + Lost(MethodsOf(r.before), MethodsOf(r.after)), std::string(r.label) + ": " + r.lost);
}
LOGIC_MODULE(update)
{
    const Rows rows(kFake);
    // label, staged units ("*": none, check every installed unit), failing check (upper case: not counted), hash mismatch, nothing installed before (first install) | outcome, folder versions a b c d, rollback slots a b c d, failure record, checks run before the swap (Before) and after it (After), records cleared, installed units with files missing (none)
    const Case cases[] = {
        { "all pass: all new, no record, the older slot dropped", "abcd", "", false, false, Outcome::Done, "2222", "1111", "", "abc", "abc", "abcd" },
        { "c alone passes: c and what it requires (a b, current) cleared", "c", "", false, false, Outcome::Done, "1121", "0010", "", "c", "c", "abc" },
        { "b fails, b+c+d changed: b and its dependant c back, d stays new, record b only", "bcd", "b", false, false, Outcome::RolledBack, "1112", "0001", "b", "bc", "b", "d" },
        { "a changed, unchanged b fails: a blamed and back, record a; c no longer checked", "a", "b", false, false, Outcome::RolledBack, "1111", "0000", "a", "abc", "ab", "" },
        { "a fails with a+c changed, b not: c requires a through b, so c goes back too; record a only", "ac", "a", false, false, Outcome::RolledBack, "1111", "0000", "a", "abc", "a", "" },
        { "c fails with a+c changed: both blamed (a is c's transitive requirement), both back, both recorded", "ac", "c", false, false, Outcome::RolledBack, "1111", "0000", "ac", "abc", "abc", "" },
        { "a fails for now (a file could not be downloaded): nothing moves, no record, b and c not asked", "acd", "a+", false, false, Outcome::Later, "1111", "0000", "", "a", "a", "" },
        { "first install, a fails for now: nothing to keep, all stay new, no record", "abcd", "a+", false, true, Outcome::Done, "2222", "----", "", "abc", "abc", "d" },
        { "a fails for now, the installed a is broken: no working version to wait with, all go in and stay, no record", "acd", "a+", false, false, Outcome::Done, "2122", "1011", "", "abc", "abc", "d", "a" },
        { "the same, and b, which requires a, fails its own check: for now too, all stay, no record", "abcd", "a+b", false, false, Outcome::Done, "2222", "1111", "", "abc", "abc", "d", "a" },
        { "the same with a broken c, which requires a: all go in and stay", "acd", "a+", false, false, Outcome::Done, "2122", "1011", "", "abc", "abc", "d", "c" },
        { "a broken d has nothing to do with a: nothing moves", "acd", "a+", false, false, Outcome::Later, "1111", "0000", "", "a", "a", "", "d" },
        { "nothing staged, check all: abc checked after only, nothing moves, abc cleared", "*", "", false, false, Outcome::Done, "1111", "0000", "", "", "abc", "abc" },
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
        const ApplyResult r = Apply(rows, tmp, st, [&](const Row& u) { Installed i{ !k.fresh, "1", "", !strchr(k.broken, *u.id) }; if (!k.fresh) i.files = { { "v", "" } }; return i; }, disk, chk, [&](const Record& f) { record += f.unit; combo.clear(); for (auto& [u, v] : f.versions) combo += u + v; CHECK_EQ(combo, want); });
        std::string got, slots, cleared; bool keepLeft = false;
        for (int i : r.cleared) cleared += kFake[i].id;
        for (auto& row : kFake) { got += Read(tmp / row.folder / "v"); slots += Read(tmp / row.rollback / "v"); keepLeft |= fs::exists(tmp / (std::string(row.rollback) + ".new")) || fs::exists(tmp / pm::install_root::kMovingJsonA); }
        // each row: outcome, the folders on disk, the rollback slots, the record, which checks ran, the records cleared; no half slot and no journal left
        bool still = k.out != Outcome::Later || disk.moves == 0;   // Later: not even moved and moved back, and what was staged is still there
        for (auto& s : st) still = still && (k.out != Outcome::Later || Read(s.dir / "v") == "2");
        const bool ok = still && r.outcome == k.out && (k.out != Outcome::Done || r.unit == std::string(k.fail).substr(0, 1) || isupper(*k.fail)) && got == k.disk && slots == k.slots && record == k.record && chk.after == k.checked && cleared == k.cleared && !keepLeft;
        CHECK_EQ(std::string(ok ? "" : k.label) + (ok ? "" : " got " + got + "/" + slots + "/" + record + "/" + chk.after + "/" + cleared), std::string());
        CHECK_EQ(chk.before, std::string(k.before));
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
        const auto run = [&](DiskFs& disk, const char* fail, std::vector<Staged> what, bool together = false, bool written = true) {
            FakeChecks chk; chk.fail = fail; chk.at = [&] { std::string m; for (auto& [id, x] : marks) m += id + (x.first ? "m" : "") + (x.second ? "t" : ""); tried += tried.empty() || !tried.ends_with(m) ? m : ""; };
            const auto there = [&](const Row& r) { Installed in{ true, "1" }; const bool two = Read(tmp / r.folder / "v") == "2"; in.files = { { "v", hashOf(two ? "2" : "1") }, two ? OwnFile{ fs::path("y") / "z", hash2 } : OwnFile{ "x", hashOf("1") } }; return in; };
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
        const auto said = [&](const ApplyResult& r) { std::string w; for (int i : r.waits) w += rows[i].id; return std::to_string(int(r.outcome)) + " " + gens(false) + " " + w + " " + r.waitsFor + (clean().empty() ? "" : " left " + clean()); };
        {
            fresh(); DiskFs d; run(d, "", st); std::vector<Staged> was; for (auto& r : kFake) if (*r.id != 'a') was.push_back({ IndexOf(rows, r.id), "1", tmp / r.rollback, {} });
            const std::string back = said(run(d, "", was)); CHECK_EQ("going back later: " + back + "/" + gens(true), "going back later: 0 2111  /1222");   // (a stays: its fake check takes version 2 only)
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
        { fresh(); DiskFs d; d.held = "d"; CHECK_EQ("d held, all or none: " + said(run(d, "", st, true)), "d held, all or none: 5 1111 abcd player (pid 7)"); }
        { fresh(); DiskFs d; d.held = "c"; d.quiet = 1; CHECK_EQ("a player that starts between: " + said(run(d, "", st)), "a player that starts between: 5 1111 abcd player (pid 7)"); }   // asked once before; then the mark stands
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
    // going back: c's version did not pass; an older one that fits the b here, else the b that fits it too, else without c
    const auto back = [&](std::vector<Part> b, std::vector<Part> c) {
        std::vector<Slot> s(2); s[0].id = "b"; s[1].id = "c"; Part failed = part(2, 2); failed.id = "c"; s[1].now = &failed;
        for (Part& p : b) s[0].to.push_back(&p); s[0].now = s[0].to[0]; for (Part& p : c) s[1].to.push_back(&p);
        const auto r = GoBack(s, 1, ""); std::string t; for (size_t i = 0; i < r.size(); i++) t += !r[i] ? "-" : std::to_string(r[i]->speaks.at("i").now);
        return t; };
    CHECK_EQ(back({ part(1, 2, true) }, { part(1, 1) }) + " " + back({ part(2, 2, true), part(1, 1, true) }, { part(1, 1) }) + " " + back({ part(2, 2, true) }, { part(1, 1) }) + " " + back({ part(2, 2, true) }, {}), std::string("21 11 2- 2-"));

    // Superseded: a waiting unit Setup's own carry the same or a newer version of goes; an older one or one they lack stays
    // (Setup's keep-or-take is Plan's Verdicts, covered by the plan rows above)
    CHECK_EQ(Superseded({ { "b", "2" }, { "c", "3" }, { "d", "1" }, { "a", "1" } }, { { "b", "2" }, { "c", "2" }, { "a", "4" } }), (std::vector<int>{ 0, 3 }));
    // a run that could not fetch a part never ends as done; without one, and for every other word and code, nothing changes
    CHECK_EQ(LateExit(0, true) * 1000 + LateExit(2, true) * 100 + LateExit(0, false) * 10 + LateExit(1, false), 1201);   // a failed part is never exit 0
    const std::wstring words = std::wstring(LateStatus(L"UpToDate", true)) + L" " + LateStatus(L"Downloaded", true) + L" " + LateStatus(L"UpToDate", false);
    CHECK(words == L"Error Downloaded UpToDate");   // nor up to date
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
    const bool asked = pm::RequestAutoUpdate(key, Done, SlowStart); const bool ended = g_left;
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    const bool second = pm::RequestAutoUpdate(key, Done, SlowStart);   // while the first is in flight: refused
    std::printf("update: the ask returned after %.1f ms; the launch had %s\n", ms, ended ? "ENDED (the ask waited for it)" : "not ended");
    SetEvent(g_go);
    CHECK(asked && !ended);
    CHECK(!second);
    unsigned long long stamp = 0; DWORD sz = sizeof(stamp);   // one launch, LastAutoLaunch written after it
    CHECK(DonesReach(1) && g_starts == 1 && g_launched == 1 && RegGetValueW(HKEY_CURRENT_USER, key.c_str(), L"LastAutoLaunch", RRF_RT_REG_QWORD, nullptr, &stamp, &sz) == ERROR_SUCCESS && stamp);
    const int n = g_dones;   // inside 24 h: asked, no launch
    CHECK(pm::RequestAutoUpdate(key, Done, SlowStart) && DonesReach(n + 1) && g_starts == 1 && g_launched == 1);
    // S6a: every other launch (About page buttons, route recheck) goes through PostLaunch: the post returns before a slow job ends
    ResetEvent(g_go); g_left = false; const int s0 = g_starts, d0 = g_dones;
    const bool posted = pm::PostLaunch([] { Done(SlowStart(L"--check"), 0); }); const bool left = g_left;
    SetEvent(g_go);
    CHECK(posted && !left);
    CHECK(DonesReach(d0 + 1) && g_starts == s0 + 1);
    CloseHandle(g_go);
}
