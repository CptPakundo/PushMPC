// Module "thread_stack": contract check of platform/os/thread_stack.h on real threads of this process (Windows x64).
#include "logic_test.h"
#include "../../platform/os/thread_stack.h"
#if defined(_WIN32) && defined(_M_X64)
#include <malloc.h>
#include <algorithm>
#include <atomic>
#include <string>
#include <thread>

static std::vector<void*> s_own;   // the frames the parked thread took itself
__declspec(noinline) static void Park(HANDLE ready, HANDLE go, size_t n)
{
    volatile char* room = static_cast<volatile char*>(_alloca(n)); room[0] = room[n - 1] = 1;   // a frame pointer: the walk needs a saved register
    s_own.resize(32); s_own.resize(CaptureStackBackTrace(0, 32, s_own.data(), nullptr));
    SetEvent(ready); WaitForSingleObject(go, INFINITE); room[0] = 2;
}

// the child of the last check: the first thread leaves through ExitProcess while another reads its stack without pause
LOGIC_TOOL(thread_stack_exit) {
    std::atomic<int> reads = 0;
    std::thread([&, first = GetCurrentThreadId()] { for (;; ++reads) pm::ThreadFrames(first, 40); }).detach();
    while (reads < 100) Sleep(1);
    ExitProcess(0);
}

LOGIC_MODULE(thread_stack) {
    const HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr), go = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::thread parked([&] { Park(ready, go, 4000); });
    WaitForSingleObject(ready, INFINITE);
    const std::vector<DWORD64> f = pm::ThreadFrames(GetThreadId(parked.native_handle()), 40);
    SetEvent(go); parked.join(); CloseHandle(ready); CloseHandle(go);
    CHECK_MSG(s_own.size() > 2 && f.size() > s_own.size() && std::equal(s_own.begin() + 1, s_own.end(), f.end() - (s_own.size() - 1), [](void* a, DWORD64 b) { return DWORD64(a) == b; }),
              "a parked thread: %zu frames read, %zu of its own", f.size(), s_own.size());   // from Park's caller up

    // a thread that loads and unloads a DLL without pause holds the loader's locks at any moment: the reader comes back every time
    constexpr int kReads = 20000;
    std::atomic<bool> stop = false; std::atomic<int> reads = 0; std::atomic<long> unloads = 0;
    std::thread busy([&] { while (!stop) { if (const HMODULE m = LoadLibraryW(L"msimg32.dll")) FreeLibrary(m); if (!GetModuleHandleW(L"msimg32.dll")) ++unloads; } });
    std::thread reader([&] { while (!stop && reads < kReads) { pm::ThreadFrames(GetThreadId(busy.native_handle()), 40); ++reads; } });
    int stuckAt = -1;
    for (int last = -1; stuckAt < 0 && WaitForSingleObject(reader.native_handle(), 10000) == WAIT_TIMEOUT; last = reads) if (reads == last) stuckAt = last;
    stop = true;
    if (stuckAt >= 0) ResumeThread(busy.native_handle());   // the reader cannot: the test ends by itself
    reader.join(); busy.join();
    CHECK_MSG(stuckAt < 0, "the reader of a thread that unloads a DLL stands still after %d reads", stuckAt);
    CHECK_MSG(unloads > 0, "msimg32.dll never left the process: the check above proves nothing");

    // ExitProcess ends the reader too: never while it has the leaving thread suspended. A child that hangs is ended by the suite's own clock (tests/suites.json):
    // how long a child takes is the PC's load, so this test has no clock for it
    int ended = 0;
    for (int i = 0; i < 20; ++i) {
        wchar_t self[MAX_PATH] = {}, cmd[] = L"logic_test --tool thread_stack_exit"; GetModuleFileNameW(nullptr, self, MAX_PATH);
        STARTUPINFOW si = { sizeof si }; PROCESS_INFORMATION pi = {};
        if (!CreateProcessW(self, cmd, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) break;
        DWORD rc = 1; WaitForSingleObject(pi.hProcess, INFINITE); ended += GetExitCodeProcess(pi.hProcess, &rc) && rc == 0;
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    }
    CHECK_EQ(ended, 20);
}
#endif
