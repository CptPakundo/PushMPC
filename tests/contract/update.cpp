// Module "update": contract check of the update loop (logic/update/update.h) on a temp folder: a fake unit list
// a <- b <- c (b requires a, c requires b) + d (alone); no download, no registry, no install folder. One table of
// apply cases, asserted on the folder contents on disk; then the plan rules.
#include "logic_test.h"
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
using pm::components::Check; using pm::components::Install; using pm::components::Kind; using pm::components::Variant; using pm::components::Signature;

namespace {
const Row kFake[] = {
    { "a", Kind::Fetched, "a", "previous/a", "", Variant::Vendor, Install::Required, Check::RuntimeLoad, Signature::Release, false },
    { "b", Kind::Built, "b", "previous/b", "a", Variant::None, Install::Required, Check::CoreStartup, Signature::Release, false },
    { "c", Kind::Built, "c", "previous/c", "b", Variant::None, Install::Required, Check::FilterRegister, Signature::Release, false },
    { "d", Kind::Built, "d", "previous/d", "", Variant::None, Install::IfPresent, Check::None, Signature::Release, true },
};
std::string Read(const fs::path& p) { std::ifstream s(p, std::ios::binary); std::stringstream b; b << s.rdbuf(); return s ? b.str() : "-"; }
void Put(const fs::path& p, const std::string& v) { fs::create_directories(p.parent_path()); std::ofstream(p, std::ios::binary) << v; }
struct DiskFs : Fs {
    int moves = 0;
    bool Move(const fs::path& a, const fs::path& b) override { moves++; std::error_code e; fs::create_directories(b.parent_path(), e); fs::rename(a, b, e); return !e; }
    bool Exists(const fs::path& p) override { return fs::exists(p); }
    void Remove(const fs::path& p) override { std::error_code e; fs::remove_all(p, e); }
    std::string Hash(const fs::path& p) override { return std::to_string(std::hash<std::string>{}(Read(p))); }
};
struct FakeChecks : Checks {
    std::string fail; std::string before, after;   // fail: "b" fails b's check, "B" = b's check does not count; a is judged where it is staged, "a+" = later, "a+b" = and b's check fails
    void Before(const Row& r) override { before += r.id; }
    std::optional<std::string> Staged(const Row& r, const fs::path& dir) override { if (r.check != Check::RuntimeLoad) return {}; return Read(dir / "v") == "2" ? After(r) : "not the staged folder"; }
    std::optional<std::string> After(const Row& r) override { after += r.id; later = fail.find(r.id + std::string("+")) != std::string::npos; if (fail.find(r.id) != std::string::npos) return "fails"; if (!fail.empty() && fail[0] == (r.id[0] & ~32)) return {}; return ""; }
};
struct Case { const char* label; const char* staged; const char* fail; bool badHash, fresh; Outcome out; const char* disk; const char* slots; const char* record; const char* before; const char* checked; const char* cleared; const char* broken = ""; };
// the automatic check's ask (platform/os/updater_launch.h) with a slow fake launch: it waits for g_go (2 s at most), never starts a process
HANDLE g_go = nullptr; std::atomic<int> g_starts{ 0 }, g_dones{ 0 }, g_launched{ 0 }; std::atomic<bool> g_left{ false };
bool SlowStart(const wchar_t* arg) { ++g_starts; WaitForSingleObject(g_go, 2000); g_left = true; return wcscmp(arg, L"--auto") == 0; }
void Done(bool launched, double) { g_launched += launched; ++g_dones; }
bool DonesReach(int n) { for (int i = 0; i < 500 && g_dones < n; ++i) Sleep(10); return g_dones >= n; }
}  // namespace

LOGIC_MODULE(update)
{
    const Rows rows(kFake);
    // label, staged units ("*": none, check every installed unit), failing check (upper case: not counted), hash mismatch, nothing installed before (first install) | outcome, folder versions a b c d, rollback slots a b c d, failure record, checks run before the swap (Before) and after it (After), records cleared, installed units with files missing (none)
    const Case cases[] = {
        { "all pass: all new, no record, .keep dropped", "abcd", "", false, false, Outcome::Done, "2222", "1111", "", "abc", "abc", "abcd" },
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
        const ApplyResult r = Apply(rows, tmp, st, [&](const Row& u) { return Installed{ !k.fresh, "1", "", !strchr(k.broken, *u.id) }; }, disk, chk, [&](const Record& f) { record += f.unit; combo.clear(); for (auto& [u, v] : f.versions) combo += u + v; CHECK_EQ(combo, want); });
        std::string got, slots, cleared; bool keepLeft = false;
        for (int i : r.cleared) cleared += kFake[i].id;
        for (auto& row : kFake) { got += Read(tmp / row.folder / "v"); slots += Read(tmp / row.rollback / "v"); keepLeft |= fs::exists(tmp / (std::string(row.rollback) + ".keep")) || fs::exists(tmp / (std::string(row.folder) + ".failed")); }
        // each row: outcome, the folders on disk, the rollback slots, the record, which checks ran, the records cleared; no .keep / .failed left
        bool still = k.out != Outcome::Later || disk.moves == 0;   // Later: not even moved and moved back, and what was staged is still there
        for (auto& s : st) still = still && (k.out != Outcome::Later || Read(s.dir / "v") == "2");
        const bool ok = still && r.outcome == k.out && (k.out != Outcome::Done || r.unit == std::string(k.fail).substr(0, 1) || isupper(*k.fail)) && got == k.disk && slots == k.slots && record == k.record && chk.after == k.checked && cleared == k.cleared && !keepLeft;
        CHECK_EQ(std::string(ok ? "" : k.label) + (ok ? "" : " got " + got + "/" + slots + "/" + record + "/" + chk.after + "/" + cleared), std::string());
        CHECK_EQ(chk.before, std::string(k.before));
    }
    // the one file test: a file is no folder, a folder no file, a missing name neither
    Put(tmp / "file" / "f.txt", "1"); const std::wstring dir = (tmp / "file").wstring(), file = dir + L"\\f.txt", none = dir + L"\\g.txt";
    CHECK(pm::FileExists(file) && !pm::FileExists(dir) && !pm::FileExists(none) && pm::DirExists(dir) && !pm::DirExists(file) && !pm::DirExists(none));
    std::error_code ec; fs::remove_all(tmp, ec);

    // plan: a = vendor variant, d = if-present + experimental by default
    std::map<std::string, Installed> have = { { "a", { true, "1", "pa" } }, { "b", { true, "1", "mb" } }, { "c", { true, "1", "mc" } } };
    auto in = [&](const Row& r) { auto it = have.find(r.id); return it == have.end() ? Installed{} : it->second; };
    auto plan = [&](std::vector<Entry> rel, const char* vendor) { std::string s; for (auto& c : Plan(rows, rel, in, vendor).changes) s += std::string(rows[c.row].id) + (c.experimental ? "*" : ""); return s; };
    // newer -> change; same version, other identity -> change; same + same -> none; older -> none
    CHECK_EQ(plan({ { "b", "2", "", "x" }, { "c", "1", "", "other" }, { "a", "1", "AMD", "pa" }, { "a", "1", "NVIDIA", "pa" } }, "NVIDIA"), std::string("bc"));
    CHECK_EQ(plan({ { "b", "0" }, { "c", "1", "", "MC" } }, "NVIDIA"), std::string(""));   // older; identity compared case-insensitively
    // vendor: the PC's vendor entry picked; none for it -> unchanged and noted
    CHECK_EQ(plan({ { "a", "1", "NVIDIA", "pa" }, { "a", "1", "AMD", "pb" } }, "AMD"), std::string("a"));
    CHECK_EQ(Plan(rows, { { "a", "2", "AMD" } }, in, "NVIDIA").noVendorEntry.size(), size_t(1));
    // if-present: d missing -> skipped; present -> planned; experimental from the row unless the entry says
    CHECK_EQ(plan({ { "d", "2" } }, "NVIDIA"), std::string(""));
    have["d"] = { true, "1" };
    CHECK_EQ(plan({ { "d", "2" } }, "NVIDIA") + plan({ { "d", "2", "", "", 0 }, { "b", "2", "", "", 1 } }, "NVIDIA"), std::string("d*b*d"));
    // fetched a follows the pin of the release whose b (requires a) is in place after the run: an older pin is followed; b kept
    // (older) -> a kept, or with no a installed (nothing to keep) a planned; b taken with an older c (c kept) -> a follows the pin
    CHECK_EQ(plan({ { "a", "0", "NVIDIA" } }, "NVIDIA") + "|" + plan({ { "a", "1", "NVIDIA", "other" }, { "b", "0" } }, "NVIDIA") + "|"
             + std::to_string(Plan(rows, { { "a", "1", "NVIDIA" }, { "b", "0" } }, [&](const Row& r) { return r.id[0] == 'a' ? Installed{} : in(r); }, "NVIDIA").changes.size())
             + plan({ { "a", "0", "NVIDIA" }, { "b", "2" }, { "c", "0" } }, "NVIDIA"), std::string("a||1ab"));
    // installed files bad at the same version -> reinstalled
    have["c"].filesOk = false;
    CHECK_EQ(plan({ { "c", "1" } }, "NVIDIA"), std::string("c"));
    // failure records keyed on the combination: the same combination offered again -> held, dependants too; one blamed unit newer -> tried again
    const std::vector<Record> rec = { { "a", { { "a", "2" }, { "c", "2" } } }, { "c", { { "a", "2" }, { "c", "2" } } } };
    auto held = [&](std::vector<Entry> rel) { auto p = Plan(rows, rel, in, "NVIDIA", rec); return std::to_string(p.changes.size()) + "/" + std::to_string(p.held.size()); };
    CHECK_EQ(held({ { "a", "2", "NVIDIA" }, { "b", "2" }, { "c", "2" } }) + " " + held({ { "a", "2", "NVIDIA" }, { "b", "2" }, { "c", "3" } }), std::string("0/3 3/0"));
    // Superseded: a waiting unit Setup's own carry the same or a newer version of goes; an older one or one they lack stays
    // (Setup's keep-or-take is Plan's Verdicts, covered by the plan rows above)
    CHECK_EQ(Superseded({ { "b", "2" }, { "c", "3" }, { "d", "1" }, { "a", "1" } }, { { "b", "2" }, { "c", "2" }, { "a", "4" } }), (std::vector<int>{ 0, 3 }));
    // a run that could not fetch a part never ends as done; without one, and for every other word and code, nothing changes
    CHECK_EQ(LateExit(0, true) * 1000 + LateExit(2, true) * 100 + LateExit(0, false) * 10 + LateExit(1, false), 1201);   // a failed part is never exit 0
    const std::wstring words = std::wstring(LateStatus(L"UpToDate", true)) + L" " + LateStatus(L"Downloaded", true) + L" " + LateStatus(L"UpToDate", false);
    CHECK(words == L"Error Downloaded UpToDate");   // nor up to date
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
