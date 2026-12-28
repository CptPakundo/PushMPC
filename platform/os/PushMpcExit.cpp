// PushMpcExit.dll: ends a process that is already exiting without running the remaining DLLs' ends (exit_first.h says why and when; what it is asked lies in the process's page).
// It is loaded behind the makers' libraries, so its end runs before theirs. On DLL_PROCESS_DETACH with lpReserved != NULL (the process ends: the exe's CRT has already run its atexit handlers and static
// destructors, i.e. the player has saved its settings) it terminates the process with the exit code given to ExitProcess, after the core's own last step, which takes no lock and no memory: the threads
// that held them are gone. The OS reclaims memory, handles and GPU allocations. A FreeLibrary (lpReserved == NULL) does nothing.
// NGX's case, which it was made for: the warm NGX cache (pushcore keeps the NGX core initialised between the files of one MPC-HC session) is still alive when MPC-HC calls ExitProcess, and the NGX DLLs
// shut NGX down from their end: under the loader lock, with every other thread gone, that creates a D3D12 device and waits in the driver (stack: ntdll!LdrShutdownProcess -> 160_E658703 (NGX) ->
// D3D12CoreCreateLayeredDevice -> nvwgf2umx -> NtGdiDdDDIUnlock2). It took 8-18 s in some closes, after the graph was long gone.
#include "exit_first.h"
#include <winternl.h>

extern "C" __declspec(dllexport) void PushMpcExit_Reads1() {}   // pm::kExitReads
static HMODULE g_self = nullptr;
static pm::Exits* g_exits = nullptr;   // opened as this is loaded: the end only reads

// Every player of this user writes into one file, for years: from here on it begins anew, which asks for its size alone and holds nobody up. An end is two lines of 1,024 bytes at most, 300 as a rule: about 800 ends
static constexpr DWORD kMostBytes = 256 * 1024;

static void LogLine(DWORD code)
{
    if (!g_exits->log[0]) return;
    WIN32_FILE_ATTRIBUTE_DATA is{}; const bool full = GetFileAttributesExW(g_exits->log, GetFileExInfoStandard, &is) && (is.nFileSizeHigh || is.nFileSizeLow >= kMostBytes);
    HANDLE f = CreateFileW(g_exits->log, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, full ? CREATE_ALWAYS : OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME t; GetLocalTime(&t);
    LARGE_INTEGER q, fr; QueryPerformanceCounter(&q); QueryPerformanceFrequency(&fr);
    const LONG64 mq = g_exits->marked, fq = g_exits->firstMarked;
    const unsigned long sinceMark = mq ? (unsigned long)((q.QuadPart - mq) * 1000 / fr.QuadPart) : 0;
    const unsigned long sinceFirst = fq ? (unsigned long)((q.QuadPart - fq) * 1000 / fr.QuadPart) : 0;
    // what is still alive at this point (a slow kernel-side exit afterwards scales with GPU allocations and handles)
    DWORD handles = 0; GetProcessHandleCount(GetCurrentProcess(), &handles);
    FILETIME c0, e0, k0, u0; ULARGE_INTEGER k = {}, u = {};
    if (GetProcessTimes(GetCurrentProcess(), &c0, &e0, &k0, &u0)) { k.LowPart = k0.dwLowDateTime; k.HighPart = k0.dwHighDateTime; u.LowPart = u0.dwLowDateTime; u.HighPart = u0.dwHighDateTime; }
    wchar_t exe[MAX_PATH] = {}; GetModuleFileNameW(nullptr, exe, MAX_PATH); const wchar_t* program = exe; for (const wchar_t* c = exe; *c; ++c) if (*c == L'\\') program = c + 1;
    char b[1024];
    const int n = wsprintfA(b, "%02u:%02u:%02u.%03u [%lu] qpc %lu ms process exit: remaining DLL detach skipped (TerminateProcess, exit code %lu); "
        "%lu ms after \"%s\" (%lu ms after the first teardown step); %lu handles, CPU kernel %lu ms user %lu ms; %.80ls\r\n",
        t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, GetCurrentThreadId(), (unsigned long)(q.QuadPart * 1000 / fr.QuadPart), code,
        sinceMark, g_exits->mark[0] ? g_exits->mark : "no teardown step reported", sinceFirst, handles, (unsigned long)(k.QuadPart / 10000), (unsigned long)(u.QuadPart / 10000), program);
    DWORD w = 0;
    WriteFile(f, b, DWORD(n), &w, nullptr);
    // RC2 F2: the DLLs loaded after this helper (their detach ran before this one; a slow exit before this line points at
    // them). The loader lock is held here, so the module list is stable. Load order (InMemoryOrderModuleList).
    char ml[1024]; int mk = wsprintfA(ml, "  loaded after the helper:");
    bool after = false; int count = 0;
    const PEB* peb = NtCurrentTeb()->ProcessEnvironmentBlock;
    if (peb && peb->Ldr) {
        const LIST_ENTRY* head = &peb->Ldr->InMemoryOrderModuleList;
        for (const LIST_ENTRY* e = head->Flink; e && e != head; e = e->Flink) {
            const LDR_DATA_TABLE_ENTRY* d = CONTAINING_RECORD(e, LDR_DATA_TABLE_ENTRY, InMemoryOrderLinks);
            if (d->DllBase == g_self) { after = true; continue; }
            if (!after || !d->FullDllName.Buffer) continue;
            const wchar_t* name = d->FullDllName.Buffer; const int len = d->FullDllName.Length / 2;
            int start = 0; for (int i = 0; i < len; ++i) if (name[i] == L'\\') start = i + 1;
            char nb[80]; int nn = WideCharToMultiByte(CP_UTF8, 0, name + start, len - start, nb, sizeof(nb) - 1, nullptr, nullptr); nb[nn > 0 ? nn : 0] = 0;
            if (mk < int(sizeof(ml)) - 100) mk += wsprintfA(ml + mk, " %s", nb);
            ++count;
        }
    }
    if (!count) mk += wsprintfA(ml + mk, " none");
    mk += wsprintfA(ml + mk, "\r\n");
    WriteFile(f, ml, DWORD(mk), &w, nullptr);
    CloseHandle(f);
}

// the C runtimes write out what was never closed at their own ends, which are not run any more. A stream that a gone thread holds ends the process there, as it would in the runtime's own end
static void WriteOut()
{
    for (const wchar_t* runtime : { L"ucrtbase.dll", L"msvcrt.dll" }) if (const HMODULE m = GetModuleHandleW(runtime)) if (const auto all = reinterpret_cast<int(__cdecl*)(void*)>(GetProcAddress(m, "fflush"))) (void)all(nullptr);
}

BOOL APIENTRY DllMain(HMODULE h, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH) { g_self = h; g_exits = &pm::TheExits(); DisableThreadLibraryCalls(h); }
    if (reason == DLL_PROCESS_DETACH && reserved && (g_exits->always || g_exits->underWay > 0)) {
        DWORD code = 0;
        if (!GetExitCodeProcess(GetCurrentProcess(), &code) || code == STILL_ACTIVE) code = 0;
        if (void (*const last)() = g_exits->last) last();
        LogLine(code);
        if (!g_exits->always) WriteOut();
        TerminateProcess(GetCurrentProcess(), code);
    }
    return TRUE;
}
