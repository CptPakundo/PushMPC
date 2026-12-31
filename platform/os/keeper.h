// What a player lends from the system for a title comes back however the player ends (Windows): a helper outside the player. The player asks
// for it at every loan (Watch); the helper is a mode of a program that is installed already (the updater's --give-back), waits for the
// player's end with no timer, gives back what the records of the loans still name, and ends. No loan = no helper. One per player: it holds a
// kernel object named after the player, so every module of a player, loaded anew or beside another, finds it, and one the user ended is
// started again at the next loan. What is lent and how it goes back is the callers' (platform/display/hdr_lent.h).
// Not covered: whatever ends the helper together with the player (a job that allows no way out, "end process tree"): the next player start.
#pragma once
#ifdef _WIN32
#include <functional>
#include <string>
#include <vector>
#include "process.h"
#include "updater_launch.h"   // StartHidden
#include "../../engine/include/pushmpc/pm_root.h"
#include "../../logic/settings/adapter_arg.h"   // NumberArg

namespace pm::keeper {

inline constexpr const wchar_t* kArg = L"--give-back";   // <this> <player's pid> <its start time>

inline std::wstring NameOf(uint32_t pid, uint64_t start) { return ScopedName(names::kLentMutexWin) + L"-" + std::to_wstring(pid) + L"-" + std::to_wstring(start); }
inline bool Waits(uint32_t pid, uint64_t start)
{
    const HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, NameOf(pid, start).c_str());
    if (h) CloseHandle(h);
    return h != nullptr;
}
// The player's side, at a loan: true = its helper waits, or has just been started.
inline bool Watch(const std::wstring& exe, const std::wstring& arg)
{
    const uint32_t pid = GetCurrentProcessId(); const uint64_t start = hdr::OwnStartTime();
    return Waits(pid, start) || (GetFileAttributesW(exe.c_str()) != INVALID_FILE_ATTRIBUTES
        && StartHidden(exe, L"\"" + exe + L"\" " + arg + L" " + std::to_wstring(pid) + L" " + std::to_wstring(start), DETACHED_PROCESS | BELOW_NORMAL_PRIORITY_CLASS, true));
}
// The helper's side, its whole life: args = the pid and the start time. 64 = no such arguments, 2 = the player cannot be watched: nothing touched.
inline int Run(const std::vector<std::wstring>& args, const std::vector<std::function<void()>>& giveBack)
{
    const uint32_t pid = args.size() == 2 ? uint32_t(NumberArg(args[0])) : 0;
    const uint64_t start = pid ? NumberArg(args[1]) : 0;
    if (!start) return 64;
    const HANDLE mine = CreateMutexW(nullptr, FALSE, NameOf(pid, start).c_str());   // never closed: it goes with this process
    if (mine && GetLastError() == ERROR_ALREADY_EXISTS) return 0;                   // two loans at once started two
    if (!hdr::WaitForEnd(pid, start)) return 2;
    for (const auto& g : giveBack) g();
    return 0;
}

}  // namespace pm::keeper
#endif
