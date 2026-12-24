// own_world.cpp: the first thing a test suite does on Windows, before main: a process that reads the user's own settings root starts itself
// again in a root, a data folder and an engine log of its own (platform/store/own_root.h) and ends with that run's exit code. So a suite
// started by hand has what scripts/run-tests.py gives it. Not set in place: a library the program links may have read the old root by now.
// cmake/pm_data_root.cmake adds this file to every program tests/suites.json names; run-tests.py looks for kMark in each program it starts.
#ifdef _WIN32
#include <windows.h>
#include <cstdio>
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

const struct World { World() { if (pm::Root() == pm::names::kRegRoot) ExitProcess(UINT(StartAgain())); } } kWorld;
}  // namespace
#endif
