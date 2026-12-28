// own_world.cpp: the first thing a test suite does on Windows, before main: a process that reads the user's own settings root starts itself
// again in a root, a data folder and an engine log of its own (platform/store/own_root.h) and ends with that run's exit code. So a suite
// started by hand has what scripts/run-tests.py gives it. Not set in place: a library the program links may have read the old root by now.
// And no test ends without a word: what it said is out at once, and a fault nobody handles is told with the way there.
// cmake/pm_data_root.cmake adds this file to every program tests/suites.json names; run-tests.py looks for kMark in each program it starts.
#ifdef _WIN32
#include <windows.h>
#include <dbghelp.h>
#include <cstdio>
#include <cstring>
#include <iterator>
#include "../../platform/store/own_root.h"

namespace {
const char kMark[] = "pushmpc test suite: a world of its own";

int StartAgain()
{
    const pm::test::OwnRoot own(L"hand");   // the child inherits all of it; it goes when the child has ended
    if (pm_env_wstr(L"PUSHMPC_ENGINE_LOG").empty()) _wputenv_s(L"PUSHMPC_ENGINE_LOG", (own.data + L"\\engine.log").c_str());
    std::printf("%s (%ls)\n", kMark, own.root.c_str());
    std::fflush(stdout);
    const HANDLE job = CreateJobObjectW(nullptr, nullptr);   // the run ends with this process, however it ends
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
    limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limit, sizeof limit);
    wchar_t self[MAX_PATH * 4];
    GetModuleFileNameW(nullptr, self, DWORD(std::size(self)));
    std::wstring line = GetCommandLineW();
    STARTUPINFOW si{};
    si.cb = sizeof si; si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE); si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE); si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION run{};
    if (!CreateProcessW(self, line.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED, nullptr, nullptr, &si, &run)) {
        std::printf("FAIL: the suite could not start itself in a world of its own (%lu)\n", GetLastError());
        std::fflush(stdout);
        return 1;
    }
    AssignProcessToJobObject(job, run.hProcess);
    ResumeThread(run.hThread);
    DWORD code = 1;
    WaitForSingleObject(run.hProcess, INFINITE); GetExitCodeProcess(run.hProcess, &code);
    CloseHandle(run.hThread); CloseHandle(run.hProcess); CloseHandle(job);
    return int(code);
}

template <class F> F From(HMODULE dll, const char* name) { return reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(dll, name))); }

// on the thread that died: its stack still holds the way there. Names and lines from the .pdb beside the program, else module and offset alone. A debugger or AddressSanitizer
// comes before it, and the process ends as it would have, with that code
LONG WINAPI Died(EXCEPTION_POINTERS* e)
{
    void* at[40]; const int n = CaptureStackBackTrace(0, DWORD(std::size(at)), at, nullptr);
    char dir[MAX_PATH * 4] = ""; GetModuleFileNameA(nullptr, dir, DWORD(std::size(dir))); if (char* const end = std::strrchr(dir, '\\')) *end = 0;
    const HANDLE me = GetCurrentProcess(); const HMODULE help = LoadLibraryW(L"dbghelp.dll");
    const auto open = From<decltype(&SymInitialize)>(help, "SymInitialize"); const auto name = From<decltype(&SymFromAddr)>(help, "SymFromAddr");
    const auto line = From<decltype(&SymGetLineFromAddr64)>(help, "SymGetLineFromAddr64"); const bool named = open && name && line && open(me, dir, TRUE);
    std::printf("FAIL it died: 0x%lx\n", e->ExceptionRecord->ExceptionCode);
    for (int i = -1; i < n; ++i) {
        const DWORD64 a = reinterpret_cast<DWORD64>(i < 0 ? e->ExceptionRecord->ExceptionAddress : at[i]); HMODULE m = nullptr; char file[MAX_PATH] = "";
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCSTR>(a), &m)) GetModuleFileNameA(m, file, MAX_PATH);
        const char* const last = std::strrchr(file, '\\'); std::printf("  %s %s+0x%llx", i < 0 ? "at" : "by", last ? last + 1 : file, static_cast<unsigned long long>(a - reinterpret_cast<DWORD64>(m)));
        alignas(SYMBOL_INFO) char room[sizeof(SYMBOL_INFO) + 200] = {}; auto* const s = reinterpret_cast<SYMBOL_INFO*>(room); s->SizeOfStruct = sizeof(SYMBOL_INFO); s->MaxNameLen = 199;
        DWORD64 in = 0; DWORD col = 0; IMAGEHLP_LINE64 l{}; l.SizeOfStruct = sizeof l;
        if (named && name(me, a, &in, s)) std::printf(" %s", s->Name);
        if (named && line(me, a, &col, &l)) std::printf(" (%s:%lu)", l.FileName, l.LineNumber);
        std::printf("\n");
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

const struct World { World() { std::setvbuf(stdout, nullptr, _IONBF, 0); SetUnhandledExceptionFilter(Died); if (pm::Root() == pm::names::kRegRoot) ExitProcess(UINT(StartAgain())); } } kWorld;
}  // namespace
#endif
