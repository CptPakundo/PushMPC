#include "routes/dshow/src/exit_watch.h"
#include "routes/dshow/src/log.h"
#include "routes/dshow/src/core_library.h"   // DescribePhase
#include "routes/dshow/src/PushMpcReload.h"        // pm::reload::Busy
#include <streams.h>                        // g_hInst
#include <tlhelp32.h>
#include <atomic>
#include <format>
#include <mutex>
#include <string>

// PushMpcExit.dll (next to this .ax): (re)loaded after every pushcore open so that it is initialised after pushcore,
// NGX and CUDA, and its DLL_PROCESS_DETACH runs before theirs at process exit, where it ends the process without
// the NGX shutdown that runs from the NGX DLLs' detach (see src/PushMpcExit.cpp). Unload + load moves it to the end
// of the loader's initialisation order; nothing else loads it.
using ExitMarkFn = void (*)(const char*);
static std::atomic<ExitMarkFn> g_exitMark = nullptr;
static std::mutex g_exitLock;   // the helper is unloaded and loaded again here: ExitMark takes it too
void ArmExitHelper(const char* why)
{
    std::lock_guard<std::mutex> lk(g_exitLock);
    g_exitMark = nullptr;
    wchar_t self[MAX_PATH] = {};
    GetModuleFileNameW(g_hInst, self, MAX_PATH);
    std::wstring path = self;
    path = path.substr(0, path.find_last_of(L'\\') + 1) + L"PushMpcExit.dll";
    for (int i = 0; i < 16; i++) { HMODULE h = GetModuleHandleW(path.c_str()); if (!h) break; FreeLibrary(h); }
    HMODULE h = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!h) { Log(std::format("exit helper {} not loaded (error {}): an exit with the warm NGX cache alive runs NGX's own shutdown", Narrow(path), GetLastError())); return; }
    using SetLogFn = void (*)(const wchar_t*);
    if (auto f = reinterpret_cast<SetLogFn>(GetProcAddress(h, "PushMpcExit_SetLog")))
        f((LogDir() + std::format(L"\\filter-exit-{}.log", GetCurrentProcessId())).c_str());
    g_exitMark.store(reinterpret_cast<ExitMarkFn>(GetProcAddress(h, "PushMpcExit_Mark")));
    Log(std::format("exit helper armed ({})", why));
}
bool ExitHelperArmed() { std::lock_guard<std::mutex> lk(g_exitLock); return g_exitMark.load() != nullptr; }
// the exit helper's timeline (F7): the last teardown step it is told about goes into its exit line ("N ms after ...")
void ExitMark(const char* what)
{
    std::lock_guard<std::mutex> lk(g_exitLock);
    if (auto f = g_exitMark.load()) f(what);
}

// RC2 F2: slow closes with the DLSS-G fallback (one 10.3-s close ended by MPC-HC's 0xDEADBEEF watchdog with no line after
// "pushcore closed"; one 6.8-s close with 4.35 s between "filter members released" and the exit helper). Neither
// reproduced in 15 later closes, so a stuck close now explains itself: a watchdog thread, started when the input pin
// disconnects, samples the stack of the thread doing the teardown when it is not done after 3, 6 and 9 s, and, when
// the player window is gone 2.5 s after the teardown but the process still lives (a slow exit before the exit helper),
// the stack of the player's UI thread. Sampling: suspend, walk with the x64 unwind data (RtlVirtualUnwind; no
// allocation or lock while suspended), resume, then name the frames (module + offset) and log them.
static constexpr int kFrames = 40;                     // of a sampled stack
static constexpr int kTeardownSamples = 3, kExitSamples = 5;
static constexpr DWORD kTeardownSampleMs = 3000, kExitSampleMs = 2500;
static int WalkStackNoAlloc(HANDLE th, DWORD64* pcs, int max)
{
    int n = 0;
    __try {
        CONTEXT c = {}; c.ContextFlags = CONTEXT_FULL;
        if (!GetThreadContext(th, &c)) return 0;
        for (; n < max && c.Rip; ++n) {
            pcs[n] = c.Rip;
            DWORD64 base = 0;
            PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(c.Rip, &base, nullptr);
            if (!rf) { if (!c.Rsp) { ++n; break; } c.Rip = *reinterpret_cast<DWORD64*>(c.Rsp); c.Rsp += 8; continue; }   // leaf
            PVOID hd = nullptr; DWORD64 ef = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, rf, &c, &hd, &ef, nullptr);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return n;
}
static std::string SampleThreadStack(DWORD tid)
{
    HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
    if (!th) return std::format("(thread {} not opened: error {})", tid, GetLastError());
    DWORD64 pcs[kFrames] = {};
    int n = 0;
    if (SuspendThread(th) != DWORD(-1)) { n = WalkStackNoAlloc(th, pcs, kFrames); ResumeThread(th); }
    CloseHandle(th);
    std::string out;
    for (int i = 0; i < n; ++i) {
        HMODULE m = nullptr; wchar_t path[MAX_PATH] = {};
        std::string name = "?";
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(pcs[i]), &m) && m
            && GetModuleFileNameW(m, path, MAX_PATH)) {
            std::wstring w = path; w = w.substr(w.find_last_of(L'\\') + 1); name = Narrow(w);
        }
        out += std::format("{}{}+0x{:X}", i ? " < " : "", name, m ? pcs[i] - reinterpret_cast<DWORD64>(m) : pcs[i]);
    }
    return out.empty() ? std::string("(no frames)") : out;
}
struct TeardownWatch { HANDLE done = nullptr; DWORD tid = 0; HMODULE self = nullptr; };
// the thread that owns the process's loader lock now (0 = free): PEB->LoaderLock (x64 offset 0x110), a CRITICAL_SECTION
static DWORD LoaderLockOwner()
{
    __try {
        const auto* peb = reinterpret_cast<const BYTE*>(__readgsqword(0x60));   // TEB->ProcessEnvironmentBlock (x64)
        const auto* cs = *reinterpret_cast<RTL_CRITICAL_SECTION* const*>(peb + 0x110);
        return cs ? DWORD(ULONG_PTR(cs->OwningThread)) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
HANDLE StartTeardownWatch()
{
    auto* w = new TeardownWatch;
    w->done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    w->tid = GetCurrentThreadId();
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&StartTeardownWatch), &w->self);   // the .ax stays loaded while it runs
    HANDLE mine = nullptr;
    DuplicateHandle(GetCurrentProcess(), w->done, GetCurrentProcess(), &mine, 0, FALSE, DUPLICATE_SAME_ACCESS);
    HANDLE th = CreateThread(nullptr, 0, [](LPVOID p) -> DWORD {
        auto* w = static_cast<TeardownWatch*>(p);
        const int64_t q0 = Qpc();
        bool done = false;
        for (int i = 1; i <= kTeardownSamples && !done; ++i) {
            done = WaitForSingleObject(w->done, kTeardownSampleMs) == WAIT_OBJECT_0;
            if (!done) Log(std::format("teardown watchdog: not done {:.0f} ms after the input disconnect; teardown thread {} at {}", QpcMs(Qpc() - q0), w->tid, SampleThreadStack(w->tid)));
        }
        // F-T1 follow-up: after the teardown the player may still not exit (one run: 8.7 s, ending when a detached pushcore
        // close ended); up to 5 samples 2.5 s apart while its window is hidden or gone: the UI thread, the teardown (graph)
        // thread, the loader lock's owner, our pushcore work on threads of its own and pushcore's graph lock
        for (int n = 0; n < kExitSamples && done && WaitForSingleObject(w->done, 0) == WAIT_OBJECT_0; ++n) {
            Sleep(kExitSampleMs);
            HWND wnd = pm::PlayerWindow();
            if (wnd && IsWindowVisible(wnd)) break;   // still playing (another file): not an exit
            {
                // the player is closing (its window gone or hidden) but the process still runs: where its threads are
                DWORD ui = wnd ? GetWindowThreadProcessId(wnd, nullptr) : 0;
                if (!ui) {   // the window is destroyed: the process's first thread (the UI thread of MFC players)
                    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0); THREADENTRY32 te = { sizeof(te) };
                    FILETIME best = { 0xFFFFFFFF, 0x7FFFFFFF };
                    for (BOOL ok = snap != INVALID_HANDLE_VALUE && Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
                        if (te.th32OwnerProcessID != GetCurrentProcessId() || te.th32ThreadID == GetCurrentThreadId()) continue;
                        HANDLE t = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, te.th32ThreadID); FILETIME c, e, k, u;
                        if (t && GetThreadTimes(t, &c, &e, &k, &u) && CompareFileTime(&c, &best) < 0) { best = c; ui = te.th32ThreadID; }
                        if (t) CloseHandle(t);
                    }
                    if (snap != INVALID_HANDLE_VALUE) CloseHandle(snap);
                }
                const DWORD ll = LoaderLockOwner();
                Log(std::format("exit watchdog: the player window is {} {:.1f} s after the teardown and the process still runs; UI thread {} at {}; teardown thread {} at {}; "
                                "loader lock: {}; our pushcore work: {} close(s), {} reload(s) {}; pushcore graph lock: {}",
                                wnd ? "hidden" : "gone", kExitSampleMs / 1000.0 * (n + 1), ui, ui ? SampleThreadStack(ui) : std::string("(not found)"), w->tid, SampleThreadStack(w->tid),
                                ll ? std::format("thread {}{}", ll, ll == ui ? " (the UI thread)" : ll == w->tid ? " (the teardown thread)" : "") : std::string("free"),
                                pm::reload::Busy().Closes(), pm::reload::Busy().Reloads(), pm::reload::Busy().Threads(), DescribePhase(nullptr)));
                if (pm::reload::Busy().Idle() && n >= 1) break;   // nothing of ours runs: two samples are enough
            }
        }
        CloseHandle(w->done);
        HMODULE self = w->self; delete w;
        if (self) FreeLibraryAndExitThread(self, 0);
        return 0;
    }, w, 0, nullptr);
    if (th) CloseHandle(th);
    else { if (w->self) FreeLibrary(w->self); CloseHandle(w->done); delete w; if (mine) CloseHandle(mine); return nullptr; }
    return mine;
}
