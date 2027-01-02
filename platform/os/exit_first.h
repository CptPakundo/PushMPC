// The end of a program on Windows ahead of its libraries' own (the other half of base/program_end.h). ExitProcess ends every other thread first and then runs each DLL's end, the one that came last
// before the others. A maker's library whose end waits for a thread of its own then stands for ever, with the loader's lock: NVIDIA's tensorrt_rtx_1_8.dll, when the player closes while a session is
// being made (11 of 1,020 ends aimed at it on a full PC; the files it holds stay held, and the player does not start again). Or it takes 8 to 18 s: NGX under a warm core. So PushMpcExit.dll (PushMpcExit.cpp), which
// does nothing else, is loaded behind them (LoadLast): its end runs before theirs and ends the process there, with the code it was ending with, when something is under way (UnderWay: a session is being made or released, short work, a call that stands; not one that lies open) or always, where
// somebody asked for that. The player's own is over by then: its main has returned and its program's own end has run. With nothing under way it does nothing, and every library ends as ever.
// What it reads lies in the process's page, not in it: whoever loads it anew behind other libraries changes nothing of what others asked, and no pointer into a library that may be gone is kept.
// The file lies in the filter's part, which every install on Windows has (schema/components.json: required). One from before this page ends its process always and leaves out the core's last step: it does not
// have kExitReads, so it is not used, and one that a filter of its time has loaded is let be. Where there is none (a plugin without an install, a developer's build) every library ends as ever.
// What the player wrote through a C runtime of its own DLLs and did not close is written out first; a library that comes while a session is being made stands behind the helper and ends before it.
// Test: tests/contract/leaves.cpp
#pragma once
#include "stay_loaded.h"
#include <string>
namespace pm {
#ifndef _WIN32
inline void UnderWay(int) {}   // there the end is asked of the system itself (base/program_end.h)
inline std::string LoadLast() { return {}; }
#else
}
#include "per_process.h"
#include "../../engine/include/pushmpc/pm_data_root.h"   // InstalledPart
#include <psapi.h>
#include <atomic>
#include <string>
#include <vector>
namespace pm {
struct Exits {
    std::atomic<int32_t> underWay, always;
    std::atomic<void (*)()> last;                        // the core's last step (PushCoreApi.ending): a method that is still starting is no failed start. The core is never unloaded
    std::atomic<int64_t> marked, firstMarked; char mark[96]; wchar_t log[MAX_PATH];   // the filter's: the last step of a player's way out and when; and where the line about the end goes, player-exit.log in the logs' folder where nobody said
};
inline Exits& TheExits() { return PerProcess<Exits>("pushmpc-exits-1"); }
inline void UnderWay(int by) { TheExits().underWay += by; }

inline constexpr const wchar_t* kExitDll = L"PushMpcExit.dll";
inline constexpr const char* kExitReads = "PushMpcExit_Reads1";   // its export: it reads Exits as it stands above
// the one that is loaded, or the one beside this module, or the install's; "" = there is none
inline std::wstring ExitDll()
{
    const auto of = [](HMODULE m) { wchar_t p[MAX_PATH * 2] = {}; GetModuleFileNameW(m, p, DWORD(std::size(p))); return std::wstring(p); };
    if (const HMODULE h = GetModuleHandleW(kExitDll)) return of(h);
    HMODULE me = nullptr; GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&ExitDll), &me);
    const std::wstring beside = of(me); for (const std::wstring& p : { beside.substr(0, beside.find_last_of(L'\\') + 1) + kExitDll, InstalledPart(L"filter") + L"\\" + kExitDll }) if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) return p;
    return {};
}
// behind every library there is now; at once where it is the last already. "" = done, else why not. Any module, any thread; never while the loader's lock is held
inline std::string LoadLast()
{
    const HANDLE one = CreateMutexW(nullptr, FALSE, (L"Local\\pushmpc-exits-" + std::to_wstring(GetCurrentProcessId())).c_str()); if (one) WaitForSingleObject(one, INFINITE);
    struct Give { HANDLE h; ~Give() { if (h) { ReleaseMutex(h); CloseHandle(h); } } } give{ one };
    (void)TheExits(); HMODULE h = GetModuleHandleW(kExitDll); if (h && !GetProcAddress(h, kExitReads)) return "the PushMpcExit.dll that is loaded is an older one";
    if (h) { std::vector<HMODULE> all(1024); DWORD bytes = 0; if (EnumProcessModules(GetCurrentProcess(), all.data(), DWORD(all.size() * sizeof(HMODULE)), &bytes) && bytes && bytes <= all.size() * sizeof(HMODULE) && all[bytes / sizeof(HMODULE) - 1] == h) return {}; }
    const std::wstring path = ExitDll(); if (path.empty()) return "PushMpcExit.dll is neither beside this module nor in the filter's part";
    if (Exits& e = TheExits(); !e.log[0]) if (const std::wstring logs = DataPath(L"logs"), line = logs + L"\\player-exit.log"; !logs.empty() && line.size() < MAX_PATH) lstrcpynW(e.log, line.c_str(), MAX_PATH);
    for (int i = 0; i < 16 && h; ++i) { FreeLibrary(h); h = GetModuleHandleW(kExitDll); }
    h = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH); if (!h) return "PushMpcExit.dll does not load (" + std::to_string(GetLastError()) + ")";
    if (!GetProcAddress(h, kExitReads)) { FreeLibrary(h); return "the PushMpcExit.dll of this install is an older one"; }
    return {};
}
#endif
}  // namespace pm
