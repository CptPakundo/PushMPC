// platform/gpu/last_in_line.h: everything this process does on a graphics card comes behind what every other process does there: the card's scheduler serves it only while nobody else waits, and
// stops it in the middle of a run when somebody does. For a program that works beside a player. Needs no rights, and a device of this process: before its first one there is nothing to set.
#pragma once
#ifdef _WIN32
#include <windows.h>

namespace pm {
inline long LastInLine()   // < 0: what Windows said against it
{
    constexpr int kIdle = 0;   // D3DKMT_SCHEDULINGPRIORITYCLASS_IDLE (d3dkmthk.h, which only the driver kit has)
    using Set = LONG(WINAPI*)(HANDLE, int);
    const HMODULE gdi = GetModuleHandleW(L"gdi32.dll");   // Direct3D has loaded it
    const auto set = gdi ? reinterpret_cast<Set>(reinterpret_cast<void*>(GetProcAddress(gdi, "D3DKMTSetProcessSchedulingPriorityClass"))) : nullptr;
    return set ? set(GetCurrentProcess(), kIdle) : E_NOTIMPL;
}
}  // namespace pm
#endif
