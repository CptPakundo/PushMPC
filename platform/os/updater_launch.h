// The updater's launch and when its automatic check (`--auto`) starts, for every player route. Knows no PushMPC names or
// roots: the caller gives the updater's path and its settings key (platform/os/updates.h). Windows only.
#pragma once
#ifdef _WIN32
#include "win.h"   // windows.h lean, without min / max
#include <atomic>
#include <chrono>
#include <memory>
#include <string>

namespace pm {

// S6a: the one process start of every launch here: outside the player's job where allowed (else inside it), no window (hide: the
// child's first window hidden too), handles closed at once. out: an inheritable file the child's output goes to (the caller's to close);
// process: the started process, for a caller that asks later whether it still runs (its to close)
inline bool StartHidden(const std::wstring& exe, std::wstring cmd, DWORD flags, bool hide = false, HANDLE out = nullptr, HANDLE* process = nullptr)
{
    STARTUPINFOW si{}; si.cb = sizeof(si); PROCESS_INFORMATION pi{};
    if (out) { si.dwFlags |= STARTF_USESTDHANDLES; si.hStdOutput = si.hStdError = out; }
    if (hide) { si.dwFlags |= STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE; }
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, out != nullptr, flags | CREATE_BREAKAWAY_FROM_JOB, nullptr, nullptr, &si, &pi)
        && !CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, out != nullptr, flags, nullptr, nullptr, &si, &pi))
        return false;
    CloseHandle(pi.hThread); if (process) *process = pi.hProcess; else CloseHandle(pi.hProcess);
    return true;
}
// detached, below-normal priority, no window; false when the updater is not there. --parent-pid: the updater
// stops (a download is cancelled, no install starts) when this player process exits, so nothing keeps running or
// downloading once the player is closed.
// tied = false: it outlives this process (the app's own end, which comes with the last player's)
inline bool LaunchUpdaterAt(const std::wstring& exe, const wchar_t* arg, HANDLE* process = nullptr, bool tied = true)
{
    return GetFileAttributesW(exe.c_str()) != INVALID_FILE_ATTRIBUTES &&
           StartHidden(exe, L"\"" + exe + L"\" " + arg + (tied ? L" --parent-pid " + std::to_wstring(GetCurrentProcessId()) : L""), DETACHED_PROCESS | CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS, false, nullptr, process);
}
// S6a: the one worker of every launch here (the About page's buttons, the route recheck, the automatic check): the job is posted to
// the process thread pool (no thread of its own; nothing stays running once it returns), never run on the asking thread. The pool
// holds this module loaded until the job returns (a player may close meanwhile); a job keeps no page or filter pointer. false = refused
template <class F> bool PostLaunch(F job)
{
    TP_CALLBACK_ENVIRON env; InitializeThreadpoolEnvironment(&env); SetThreadpoolCallbackRunsLong(&env);
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)&StartHidden, &self);
    SetThreadpoolCallbackLibrary(&env, self);
    F* j = new F(std::move(job));
    const bool ok = TrySubmitThreadpoolCallback([](PTP_CALLBACK_INSTANCE, void* p) { std::unique_ptr<F> j(static_cast<F*>(p)); try { (*j)(); } catch (...) {} }, j, &env);
    DestroyThreadpoolEnvironment(&env);
    if (!ok) delete j;
    return ok;
}

using UpdaterStart = bool (*)(const wchar_t* arg);              // the launch (a fake in the contract)
using UpdaterDone = void (*)(bool launched, double launchMs);   // after the attempt: launched, the launch's own time
// One process's asks. Every start of a player or of the app may ask: what is loaded goes in then, and the updater itself looks for newer versions once a day (LastCheck). A process that
// stays open asks again after kAutoCheckGapMs, and a seek that builds a player's filters again asks nothing
struct AutoAsks { std::atomic<bool> busy{ false }; std::atomic<unsigned long long> last{ 0 }; };   // last: GetTickCount64 of the last launch
constexpr unsigned long long kAutoCheckGapMs = 24ull * 3600ull * 1000ull;
// `--auto` when <key>\Enabled is not 0; returns whether it launched, ms = the launch's own time.
inline bool AutoUpdateJob(const std::wstring& key, UpdaterStart start, double& ms)
{
    HKEY k = nullptr; bool launched = false; ms = 0;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, nullptr, 0, KEY_READ, nullptr, &k, nullptr) != ERROR_SUCCESS) return false;
    DWORD en = 1, sz = sizeof(en), t = 0;
    if (RegQueryValueExW(k, L"Enabled", nullptr, &t, (BYTE*)&en, &sz) != ERROR_SUCCESS || t != REG_DWORD) en = 1;
    RegCloseKey(k);
    if (en != 0) {
        const auto t0 = std::chrono::steady_clock::now();
        launched = start(L"--auto");
        ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    }
    return launched;
}
// The Auto tick's ask for the automatic check: it only posts the job. The rule and the launch run on the updater's one worker,
// the process thread pool (no thread of its own; nothing stays running once the job returns), never on the asking thread. The
// pool holds this module loaded until the job returns (a player may close meanwhile). done (plain function pointer: keeps
// nothing of its caller) runs on the worker after the attempt. false = not asked: this process has asked, a launch is in flight
// (one at a time) or the pool refused. asks outlives the process's last job (a static).
inline bool RequestAutoUpdate(AutoAsks& asks, const std::wstring& key, UpdaterDone done, UpdaterStart start)
{
    if (const auto last = asks.last.load(); (last && GetTickCount64() - last < kAutoCheckGapMs) || asks.busy.exchange(true)) return false;
    const bool ok = PostLaunch([&asks, key, done, start] {
        double ms = 0; bool on = false;
        try { on = AutoUpdateJob(key, start, ms); } catch (...) {}
        if (on) asks.last = GetTickCount64();
        asks.busy = false;   // before done: a later ask may come at once
        if (done) done(on, ms);
    });
    if (!ok) asks.busy = false;
    return ok;
}

}  // namespace pm
#endif
