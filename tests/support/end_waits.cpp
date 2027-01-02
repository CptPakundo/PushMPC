// A maker's library as NVIDIA's is: its end waits for ever for a thread that Windows has ended by then; with PM_END_SAYS it ends the process with 9 there: its end has run (tests/contract/leaves.cpp)
#include "platform/os/win.h"
BOOL APIENTRY DllMain(HMODULE, DWORD reason, LPVOID ends)
{
    static HANDLE never = nullptr; if (reason == DLL_PROCESS_ATTACH) never = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (reason == DLL_PROCESS_DETACH && ends) { if (GetEnvironmentVariableW(L"PM_END_SAYS", nullptr, 0)) TerminateProcess(GetCurrentProcess(), 9); WaitForSingleObject(never, INFINITE); }
    return TRUE;
}
