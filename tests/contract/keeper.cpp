// Module "keeper": what a player lent comes back however the player ends (platform/os/keeper.h). Real processes: this program again as a player
// (--tool keeper_player) and as its helper (--tool keeper_helper), all in one job that ends them with the row. The driver is a file every process
// of a row reads and writes; no screen, no driver, nothing outside the run's own folder.
// A row is a list of steps. <p>=<screen>: player p starts and takes that screen (<p>=-: it lends nothing; ! after it: the helper's program is
// missing). also:<p> it takes screen U too; quit:<p> it ends at once, nothing given back; close:<p> it gives back, then ends; kill:<p>.
// up:<p> its helper waits; end:<p> we end that helper; run:<p> a helper for p started by hand; old:<p>=<screen> a record of p, put there by hand.
// claim:<screen>, free:<screen> another program holds the driver's override. turn, turnback: this program has the turn. next: the next player
// start. procs=<n>: wait until so many of our processes are left; stays=<n>: after 0.3 s there are still so many.
// calls=<every switch call so far: screen, + into Gaming, - back, ! refused>; recs=<n> records left; starts=<n> helpers started.
#ifdef _WIN32
#include "logic_test.h"
#include "platform/os/crash_store.h"
#include "platform/os/keeper.h"
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>

using namespace pm::hdr;
namespace fs = std::filesystem;
namespace {
std::wstring W(const std::string& s) { return { s.begin(), s.end() }; }
std::string Text(const fs::path& p) { std::ifstream f(p, std::ios::binary); return { std::istreambuf_iterator<char>(f), {} }; }
void Append(const fs::path& p, const std::string& s) { std::ofstream(p, std::ios::binary | std::ios::app) << s; }

struct FileTv : IGamingBackend {   // <folder>\<screen>.tv: its mode and the pid that holds the override
    fs::path dir;
    explicit FileTv(fs::path d) : dir(std::move(d)) {}
    fs::path File(uint32_t id) const { return dir / (std::string(1, char(id)) + ".tv"); }
    bool Read(uint32_t id, int& mode, uint32_t& owner) const { std::ifstream f(File(id)); return bool(f >> mode >> owner); }
    void Put(uint32_t id, int mode, uint32_t owner) const { std::ofstream(File(id)) << mode << ' ' << owner; }
    bool Available() override { return true; }
    Status DisplayIdFor(const std::string& gdi, uint32_t& id) override { id = uint32_t(gdi.back()); return fs::exists(File(id)) ? Status::Ok : Status::NotFound; }
    Status GetCaps(uint32_t, GpuHdrCaps& c) override { c.known = c.hdr10plus = c.hdr10plusGaming = true; return Status::Ok; }
    Status GetOutputMode(uint32_t id, OutputMode& m) override { int v = 0; uint32_t o = 0; if (!Read(id, v, o)) return Status::Error; m = OutputMode(v); return Status::Ok; }
    Status SetOutputMode(uint32_t id, OutputMode& m) override
    {
        int was = 0; uint32_t owner = 0; if (!Read(id, was, owner)) return Status::Error;
        const bool on = m == OutputMode::Hdr10PlusGaming, taken = owner && owner != GetCurrentProcessId() && ProcessAlive(owner, 0);
        Append(dir / "calls", std::string(1, char(id)) + (on ? "+" : "-") + (taken ? "!," : ","));
        if (taken) return Status::ResourceInUse;
        Put(id, int(m), on ? GetCurrentProcessId() : 0); m = OutputMode(was);
        return Status::Ok;
    }
    Status GetEdidHash(uint32_t, uint64_t& h) override { h = 1; return Status::Ok; }
};
std::string Key(char screen) { return std::string("k") + screen; }
std::string Gdi(char screen) { return std::string("\\\\.\\") + screen; }
std::wstring Records(const fs::path& dir) { return (dir / "rec").wstring(); }
std::wstring Self() { wchar_t p[MAX_PATH * 4] = {}; GetModuleFileNameW(nullptr, p, DWORD(std::size(p))); return p; }
std::wstring HelperArg(const fs::path& dir) { return L"--tool keeper_helper \"" + dir.wstring() + L"\""; }
HANDLE Event(const std::wstring& base, const wchar_t* what) { return CreateEventW(nullptr, FALSE, FALSE, pm::ScopedName(base + what).c_str()); }   // the same one in both processes
constexpr DWORD kCapMs = 20000;   // a row waits so long for what must come,
constexpr int kStarts = 2;        // and until this program has started and ended so often once more (a player and its helper): on a PC that starves us a process has not had its turn before

struct Proc { HANDLE h = nullptr; uint32_t pid = 0; uint64_t start = 0; HANDLE ready = nullptr, quit = nullptr, close = nullptr, also = nullptr; };

struct World {
    logic_test::Counts& lt_counts_; const char* row; fs::path dir; FileTv tv; HANDLE job = CreateJobObjectW(nullptr, nullptr);
    std::map<char, Proc> players; std::shared_ptr<void> turn; int serial = 0;
    World(logic_test::Counts& c, const char* what, fs::path d) : lt_counts_(c), row(what), dir(std::move(d)), tv(dir)
    {
        fs::create_directories(dir);
        for (const char s : std::string("TU")) tv.Put(uint32_t(s), int(OutputMode::Hdr10), 0);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{}; li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li);
    }
    ~World() { TerminateJobObject(job, 1); Until(0); CloseHandle(job); for (auto& [n, p] : players) for (const HANDLE h : { p.h, p.ready, p.quit, p.close, p.also }) CloseHandle(h); std::error_code ec; fs::remove_all(dir, ec); }
    int Running() const { JOBOBJECT_BASIC_ACCOUNTING_INFORMATION a{}; QueryInformationJobObject(job, JobObjectBasicAccountingInformation, &a, sizeof a, nullptr); return int(a.ActiveProcesses); }
    template <class Is> bool Wait(Is is)
    {
        const auto until = [&](auto over) { while (!is()) { if (over()) return is(); Sleep(5); } return true; };
        DWORD t = 0; if (until([&] { return (t += 5) > kCapMs; })) return true;
        for (int i = 0; i < kStarts; ++i) {
            const HANDLE h = Start(L"--tool keeper_turn", nullptr, false); const bool came = until([&] { return !h || Signalled(h); });
            if (h) CloseHandle(h);
            if (came) return true;
        }
        return false;
    }
    static bool Signalled(HANDLE h) { return WaitForSingleObject(h, 0) == WAIT_OBJECT_0; }
    bool Came(HANDLE h) { return h && Wait([&] { return Signalled(h); }); }
    bool Until(int n) { return Wait([&] { return Running() == n; }); }
    HANDLE Start(std::wstring cmd, uint32_t* pid = nullptr, bool ours = true)   // this program, in the job, no console (its host would count as one of ours); not ours: outside the job, it is not counted
    {
        cmd = L"\"" + Self() + L"\" " + cmd; STARTUPINFOW si{ sizeof si }; PROCESS_INFORMATION pi{};
        if (!CreateProcessW(Self().c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED | DETACHED_PROCESS, nullptr, nullptr, &si, &pi)) return nullptr;
        if (ours) AssignProcessToJobObject(job, pi.hProcess);
        ResumeThread(pi.hThread); CloseHandle(pi.hThread);
        if (pid) *pid = pi.dwProcessId;
        return pi.hProcess;
    }
    std::string Calls() const { std::string c = Text(dir / "calls"); if (!c.empty()) c.pop_back(); return c; }
    void Is(bool ok, const std::string& step, const std::string& got) { logic_test::Report(lt_counts_, ok, row, __FILE__, __LINE__, ok ? std::string() : "(" + step + ": got " + got + ")"); }
    void Step(const std::string& s)
    {
        const auto is = [&](const char* w) { return s.rfind(w, 0) == 0; };
        const std::string arg = s.substr(s.find_first_of(":=") == std::string::npos ? s.size() : s.find_first_of(":=") + 1);
        FileCrashStore records(Records(dir));
        if (s.size() > 2 && s[1] == '=') {
            Proc p; const std::wstring base = L"Local\\pm-keeper-test-" + std::to_wstring(GetCurrentProcessId()) + L"-" + dir.filename().wstring() + std::to_wstring(++serial);
            p.ready = Event(base, L"-ready"); p.quit = Event(base, L"-quit"); p.close = Event(base, L"-close"); p.also = Event(base, L"-also");
            p.h = Start(L"--tool keeper_player \"" + dir.wstring() + L"\" " + W(s.substr(2, 1)) + L" " + base + (s.back() == '!' ? L" missing" : L" there"), &p.pid);
            p.start = p.h ? ProcessStartTime(p.h) : 0; players[s[0]] = p;
            Is(p.h && Came(p.ready), s, "no player");
            return;
        }
        Proc& p = players[arg.empty() ? '?' : arg[0]];
        const auto ends = [&](bool told) { Is(told && Came(p.h), s, "still there"); };
        if (is("quit:")) ends(SetEvent(p.quit)); else if (is("close:")) ends(SetEvent(p.close)); else if (is("kill:")) ends(TerminateProcess(p.h, 1));
        else if (is("also:")) Is(SetEvent(p.also) && Came(p.ready), s, "no answer");
        else if (is("up:")) Is(Wait([&] { return pm::keeper::Waits(p.pid, p.start); }), s, "no helper");
        else if (is("end:")) {   // the last helper that wrote its pid for this player: started by our player, in our job
            std::istringstream f(Text(dir / ("helper-" + std::to_string(p.pid)))); uint32_t pid = 0; for (uint32_t next; f >> next;) pid = next;
            const HANDLE h = pid ? OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr; BOOL in = FALSE;
            if (h) IsProcessInJob(h, job, &in);
            Is(h && in && TerminateProcess(h, 1) && Came(h), s, "no helper of ours"); if (h) CloseHandle(h);
        }
        else if (is("run:")) { const HANDLE h = Start(HelperArg(dir) + L" " + std::to_wstring(p.pid) + L" " + std::to_wstring(p.start)); Is(h != nullptr, s, "not started"); if (h) CloseHandle(h); }
        else if (is("old:")) Is(records.Write({ Key(arg[2]), Gdi(arg[2]), OutputMode::Hdr10, p.pid, p.start }), s, "not written");
        else if (is("claim:") || is("free:")) { int m = 0; uint32_t o = 0; tv.Read(uint32_t(arg[0]), m, o); tv.Put(uint32_t(arg[0]), m, is("claim:") ? GetCurrentProcessId() : 0); }
        else if (s == "turn") { turn = records.Turn(false); Is(turn != nullptr, s, "not had"); }
        else if (s == "turnback") turn.reset();
        else if (s == "next") { GamingController c(tv, records, GetCurrentProcessId(), OwnStartTime()); c.StartupRestoreBy(ProcessAlive); }
        else if (is("procs=")) { const int n = std::atoi(arg.c_str()); const bool ok = Until(n); Is(ok, s, std::to_string(Running())); }
        else if (is("stays=")) { Sleep(300); Is(Running() == std::atoi(arg.c_str()), s, std::to_string(Running())); }
        else if (is("calls=")) Is(Calls() == arg, s, Calls());
        else if (is("recs=")) { const size_t n = records.Load().size(); Is(n == size_t(std::atoi(arg.c_str())), s, std::to_string(n)); }
        else if (is("starts=")) { int n = 0; for (const auto& f : fs::directory_iterator(dir)) if (f.path().filename().string().rfind("helper-", 0) == 0) { const std::string t = Text(f.path()); n += int(std::count(t.begin(), t.end(), '\n')); } Is(n == std::atoi(arg.c_str()), s, std::to_string(n)); }
        else Is(false, s, "an unknown step");
    }
};

const struct { const char* what; const char* steps; } kRows[] = {
    { "quit: the player ends before it gives back", "A=T calls=T+ recs=1 quit:A procs=0 calls=T+,T- recs=0 starts=1" },
    { "killed: the helper gives back", "A=T kill:A procs=0 calls=T+,T- recs=0" },
    { "closed: it gives back itself, the helper calls nothing", "A=T close:A procs=0 calls=T+,T- recs=0 starts=1" },
    { "no loan: no helper", "A=- procs=1 kill:A calls= starts=0" },
    { "one helper for all loans of a player", "A=T up:A also:A procs=2 kill:A procs=0 calls=T+,U+,T-,U- recs=0 starts=1" },
    { "two players: one ends, the other keeps its screen", "A=T B=U kill:A procs=2 calls=T+,U+,T- recs=1 kill:B procs=0 calls=T+,U+,T-,U- recs=0" },
    { "cannot start: the loan goes on, the next start gives back", "A=T! procs=1 kill:A calls=T+ recs=1 next calls=T+,T- recs=0" },
    { "ended by the user: the next start gives back", "A=T up:A end:A kill:A procs=0 calls=T+ recs=1 next calls=T+,T- recs=0" },
    { "ended by the user: the next loan starts a new one", "A=T up:A end:A also:A up:A starts=2 kill:A procs=0 calls=T+,U+,T-,U- recs=0" },
    { "refused: the record stays, the next start gives back", "A=T claim:T kill:A procs=0 calls=T+,T-! recs=1 free:T next calls=T+,T-!,T- recs=0" },
    { "newer loan: not undone for a player that is gone", "A=T! kill:A B=T calls=T+,T-,T+ old:A=T run:A procs=2 calls=T+,T-,T+ recs=2 kill:B procs=0 calls=T+,T-,T+,T- recs=0" },
    { "its turn: the helper waits for it", "A=T up:A turn kill:A stays=1 calls=T+ turnback procs=0 calls=T+,T- recs=0" },
};
}  // namespace

LOGIC_MODULE(keeper)
{
    int n = 0;
    for (const auto& r : kRows) {
        World w(lt_counts_, r.what, fs::path(pm_env_wstr(L"PUSHMPC_DATA_DIR")) / ("keeper" + std::to_string(++n)));
        std::istringstream in(r.steps);
        for (std::string step; in >> step;) w.Step(step);
    }
    using Args = std::vector<std::wstring>; int gave = 0;
    for (const Args& a : { Args{}, Args{ L"1" }, Args{ L"0", L"5" }, Args{ L"12", L"x" } }) CHECK_EQ(pm::keeper::Run(a, { [&] { ++gave; } }), 64);   // not called by a player
    CHECK_EQ(gave, 0);
}

// <folder> <screen> <events' name> <there | missing>: takes the screen, then does what it is told
LOGIC_TOOL(keeper_player)
{
    if (argc != 4) return 64;
    const fs::path dir = argv[0]; const std::wstring base = W(argv[2]), exe = std::string(argv[3]) == "there" ? Self() : Self() + L".missing";
    FileTv tv(dir); FileCrashStore records(Records(dir));
    records.keep = [&] { return pm::keeper::Watch(exe, HelperArg(dir)); };
    GamingController c(tv, records, GetCurrentProcessId(), OwnStartTime());
    const HANDLE ready = Event(base, L"-ready"), told[] = { Event(base, L"-quit"), Event(base, L"-close"), Event(base, L"-also") };
    const auto take = [&](char screen) { c.StartupRestoreBy(ProcessAlive); c.Apply(Key(screen), Gdi(screen), 1, true, 100000); };
    if (argv[1][0] != '-') take(argv[1][0]);
    for (;;) {
        SetEvent(ready);
        switch (WaitForMultipleObjects(3, told, FALSE, INFINITE)) {   // the row ends it with its job
        case WAIT_OBJECT_0: ExitProcess(0);
        case WAIT_OBJECT_0 + 1: c.Stop(200000); return 0;
        case WAIT_OBJECT_0 + 2: take('U'); break;
        default: return 9;
        }
    }
}
// starts and ends: how long that takes here now (World::Wait)
LOGIC_TOOL(keeper_turn) { (void)argc; (void)argv; return 0; }
// <folder> <pid> <start time>: the updater's --give-back on the row's driver
LOGIC_TOOL(keeper_helper)
{
    if (argc != 3) return 64;
    const fs::path dir = argv[0];
    Append(dir / (std::string("helper-") + argv[1]), std::to_string(GetCurrentProcessId()) + "\n");
    return pm::keeper::Run({ W(argv[1]), W(argv[2]) }, { [&] { FileTv tv(dir); FileCrashStore records(Records(dir));
        GiveBackLeft(tv, records, [](const CrashRecord& r) { return ProcessAlive(r.ownerPid, r.ownerStart); }, {}, true); } });
}
#endif
