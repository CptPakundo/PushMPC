#pragma once
// part_standin.h: what the stand-in part and the player it runs in (method_host_test.cpp) tell each other, so that neither guesses by a clock:
// kReached: the part's open is reached; kGivenUp: the player gave that open up (the flaw "wakes" waits for it). Events of this process, made by the player.
#include <windows.h>
#include <string>

namespace standin {
inline constexpr const wchar_t* kReached = L"reached";
inline constexpr const wchar_t* kGivenUp = L"given-up";
inline std::wstring named(const wchar_t* what) { return L"Local\\pm-standin-" + std::to_wstring(GetCurrentProcessId()) + L"-" + what; }
inline HANDLE event(const wchar_t* what) { return OpenEventW(EVENT_ALL_ACCESS, FALSE, named(what).c_str()); }   // null: the player does not ask
}  // namespace standin
