// What the updater's files share. One subject per file:
//   run.cpp       one run: the player that started it, its output, status and paths      units.cpp   the units on disk: version, identity, failure records, root copies
//   check.cpp     the feed, the check, pending.json, the fetch                           apply.cpp   the checks of a swap, --kept, --apply
//   selftest.cpp  the self-tests (in a child process) and the runtime's load verdict     task.cpp    the logon task
//   updater.cpp   the command line, --components                                         win_host.h  the file system and the download the logic modules get
#pragma once
#include "common/pm_common.h"
#include "../../../engine/include/pushmpc/pm_names_c.h"   // PM_DATA_FOLDER_W (the data folder leaf)
#include "../../../logic/update/card_wait.h"                // what waits for a free graphics card
#include "../../../logic/update/update.h"                   // the one update loop over the component list
#include "../../../logic/components/commands.h"           // --components plan | run: the component engine's plan (Setup reads it), its executor
#include <set>

namespace pm::updater {
namespace cl = pm::components;
namespace fs = std::filesystem;
inline const std::wstring PN = names::kProductName;   // the one product name (names table)

// ------------------------------------------------------------------ options and output
struct Options {
    std::wstring command;
    std::wstring installDir, regKey = UpdateKeyDefault(), feed, channel, releasesApi = kRepoApiReleases;
    std::wstring arg1, arg2, arg3, arg4, gpu, unlocksOff, user, pins, op, id, ids, into, from, stopEvent, module;   // gpu .. pins: --components plan, provision; from: folders, |-separated, where this PC may hold the files already; op, id: --components run; ids, into: fetch
    bool save = false, dryRun = false, again = false, methods = false, withDependants = false, byAuto = false, look = false, put = false, off = false, along = false;   // --components plan --save: the --user choices are written into --install-dir's state; provision --dry-run; run --by auto
    bool beside = false;      // --beside: what waits for a free card is tried now, beside whoever uses it
    bool machine = false, noRegister = false, allowUnsigned = false, force = false, fromTask = false, testLoopback = false, quiet = false, setup = false, now = false, alone = false;   // now, alone: of --entries; setup: Setup's own install (--setup: nothing staged = check all)
    std::wstring entries;       // --entries: the installer script's list for --apply (TakeEntries)
    std::string supersededBy;   // Setup's own units (id=version|...): --apply drops a waiting unit not newer; --kept names the kept ones (logic/update)
    std::wstring testCheck;   // --test-check <what>=<ms>[,<ms>]: a test's own time for one of the self-tests, and the longer one of a later evening (none: the real one)
    DWORD parentPid = 0;
};
inline Options g;

// ------------------------------------------------------------------ run.cpp
// the player that started this updater (--parent-pid): when it exits, ParentGone is true and g_cancelEvent signalled: downloads stop
// (Progress.cancel), a running script is ended (RunHidden's cancel event), and no install starts. Cooperative on purpose: a swap in progress always finishes.
inline std::atomic<bool> g_parentGone{ false };
inline HANDLE g_cancelEvent = nullptr;
void WatchParent(DWORD pid);
void StopWith(HANDLE h);   // the same with any handle that can be waited on: --components --stop-event, the app's Stop button (h is closed here)
bool ParentGone();
void InitOutput();
void Out(const std::wstring& s);
void Prog(int pct, const std::wstring& text);   // machine-readable progress for PushMPC-Setup.exe (--machine)
void Say(const std::wstring& s);
inline std::wstring g_late;   // what this run could not fetch, in words: every status after it ends with them, and the run is not done (logic/update LateStatus, LateExit)
void SetStatus(const wchar_t* status, std::wstring message, const std::wstring* available = nullptr);   // in the registry
std::wstring Setting(const wchar_t* name);
std::wstring InstallDir();
std::wstring Dir(const wchar_t* sub);

// ------------------------------------------------------------------ units.cpp
inline const update::Rows kUnits(cl::kRows);   // the component list (logic/update plans, swaps, checks, rolls back)
using Names = std::set<std::wstring>;
Names ManifestList(const Manifest& m, const char* key, bool lower = true);   // a |-separated manifest key, lower case unless asked
std::wstring UnitDir(const cl::Row& r);
std::wstring ProductVersion();   // the installed release's number (release_list.h InstalledRelease)
int RunSetupStep(const std::wstring& action, const std::wstring& id, const std::wstring& stage, std::string* why = nullptr);   // one of Setup's steps (schema/players.json setup) through the installed Setup script; stage: where its files come from; why: its last warning
void KeepList(const std::string& release);   // the checked list in staging\ goes to the install root: every part of it that is for this PC is in. Not one of another release ("" = any) or older than the kept one
update::Installed InstalledUnit(const cl::Row& r);
int SelfTestSet();   // --selftest-set: 0 = the installed parts fit each other
std::wstring FailedKey();
std::vector<update::Record> ReadFailed();
std::wstring VanishedKey();
std::vector<update::Record> Vanished(std::wstring& gone);
void SyncRootCopies();
void DropOldRootCopies();

// ------------------------------------------------------------------ check.cpp
struct Feed { std::wstring url, sigUrl; bool none = false; };   // none: there is no release yet
struct Plan {
    Feed feed;
    std::string releaseBytes, sigBytes;
    Release rel;
    struct Unit { const cl::Row* row; ReleaseComponent c; };
    std::vector<Unit> changes;               // in row order = apply order
    bool upToDate = true;
};
bool Check(Plan& plan);      // fetch + verify + compare; writes LastCheck and the status. false = error (status Error written)
bool Download(Plan& plan);
inline constexpr const wchar_t *kPartsFor = L"PartsFor", *kPartsAsked = L"PartsAsked";   // the version, card, switches and list whose parts are all here, and those whose makers were asked, with the day (Update key)
void BringParts(bool look);   // the parts, with nobody asking; look: their makers are asked too
bool AskMethods(bool putIn, bool playing, bool waited);  // true = nothing is left to ask, or all was asked. waited: a test did not get the card earlier. the self-test of the methods nobody has asked about with these files, driver and card, with no film open. putIn: this run put files in, and it is part of that; playing: a film runs in the program that started this run, so once that has closed
struct Pending { std::string name, version, staging, release; };
std::vector<Pending> ReadPending(const std::wstring& from = Dir(pm::install_root::kPendingJson));
int TakeEntries(std::vector<Pending>& own, std::vector<Pending>& had);   // --entries: the installer script's list becomes pending.json, under this run's lock; 0, or this run's exit code
bool WritePending(const std::vector<Pending>& p);
bool Extract(const std::wstring& zip, const std::wstring& to, std::wstring& err, const std::vector<std::string>& members = {}, const std::wstring& sevenZr = {});   // members: only these (their paths in the archive); none = all; sevenZr: 7-Zip's extractor, none = Windows' tar.exe

// ------------------------------------------------------------------ selftest.cpp: exit codes of the children
enum SelfTest : int {
    kBadClsid = 10, kFilterNoLoad, kFilterNoExport, kFilterNoFactory,
    kCoreNoImage = 21, kCoreNoEntry, kCoreNoLoad, kCoreAbi, kCoreNoTest, kCoreGpuFailed, kCoreNoAdapter, kCoreCrashed,
    kRuntimeFault = 29, kRuntimeNoList,
    kTimedOut = 258, kStoodAside };
// One of them, in a process of its own, for its usual time, more once a clock ended it on an earlier evening (trial.h Seconds), and never past the end of the run where that has one (EndsBy). It is gone when this returns, or its files are not free yet: then the way back
// waits as for a player (update.h)
struct Ran { int code = -1; bool cut = false; bool aside() const { return code == kStoodAside; } };   // code: kTimedOut where a clock ended it, kStoodAside where it gave the card up or did not begin; cut: that clock was its own, not the run's end, which says nothing about the files
Ran RunChild(const wchar_t* what, const std::wstring& args, int usualSeconds, const std::string* card = nullptr, int cutBefore = 0, bool installed = false);   // what: its name, for the log and --test-check; card: the one it uses; it runs while that is free; installed: it is the installed version's (for who waits)
// the one rule of every test on a card that nobody waits for (logic/update/card_wait.h). Free: nobody else uses it and no film plays (the first question takes two seconds); false once = false for the
// rest of this run. --beside: a person wants it tried now, whoever uses the card; a film still gets it. Card "": the one a video plays on
bool CardFree(const std::string& card);
bool CardUsed(const std::string& card);   // did others use it since the look before
bool StoodAside();
constexpr int kInstallPct = 90;   // where the exchange and its checks stand on Setup's bar, in per cent
constexpr const wchar_t* kInstalling = L"Installing the update";
inline constexpr const wchar_t* kCardWaits = L"CardWaits";   // what waits for a free card (logic/update/card_wait.h), in the Update key
update::CardWait CardWaiting();
void WaitForCard(const char* what);   // it does from now on; the logon task then starts when the PC is idle, too
void CardWaitOver(int64_t last);      // it ends, unless something had to wait again since (CardWait::last)
void EndsBy(int seconds);   // the run's children together end within that, from now on (--within: those of a run that another one starts)
int SecondsLeft();          // of it; 0: it has no end
// what the engine says of these methods of a part (none named = all of them) on one card. child runs this program with the words given; a refusal said while other programs used the card
// is none (trial.h Beside)
update::Methods AskCore(const std::string& card, const std::string& part, const std::set<std::string>& methods, const std::function<Ran(const std::vector<std::string>& words)>& child);   // where a clock ended the child, what it had not said is cut short, or in use where that was not its own clock (trial.h)
int SelfTestFilter(const std::wstring& ax, const std::wstring& clsidStr);
int SelfTestCore(const std::wstring& dll, const std::wstring& runtimeRoot = L"", const std::wstring& part = L"", const std::wstring& said = L"");   // on the card of --gpu, else on the one the core takes by itself
int SelfTestRuntime(const std::wstring& dir, const std::wstring& outFile);
update::Word RuntimeVerdict(const Manifest& oldM, const Manifest& newM, const std::wstring& oldList, const std::wstring& newList, const Ran& oldRan, const Ran& newRan);

// ------------------------------------------------------------------ apply.cpp, task.cpp
int Kept();
int Apply();
std::unique_ptr<cl::Try> PartChecks();   // the test of component parts in their places (logic/components/newest.h)
enum class Task { On, Off, Sync, Follow };   // Sync: as the setting and what waits for the card say; Follow: that began or ended, and a task that is not there though updates are on stays away (the person's choice)
int RegisterTask(Task to);

// ------------------------------------------------------------------ measure.cpp
std::vector<cl::On> Here(cl::Facts& f);   // this PC (updater.cpp): every card a video can play on, the one it plays on first; that one into the facts
std::vector<cl::On> Here();
bool Unasked();   // is there a method nobody has asked about with these files, driver and cards
int Measure(bool again, bool timed, const std::function<void(const std::string&)>& out);   // --components measure [--again | --methods]
int Trial();   // --trial: one of its trials, in a process of its own
}  // namespace pm::updater
