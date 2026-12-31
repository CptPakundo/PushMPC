// platform/os/short_wait.h: a short wait between two looks at something that the card or another thread is about to finish. Windows ends Sleep(1) and std's sleep_for with its own tick,
// 15.6 ms where the player asked for no finer one (mpv asks for none, VLC 3 for 5 ms by its usual clock, and a covered window's wish does not count on Windows 11): at 60 pictures a second that is a whole
// picture. So it is where nobody else holds the tick fine; on a PC where a program does, Sleep(1) was seen to take 1.5 ms in any process (12-31). A timer of the fine kind (Windows 10 1803 on) ends when it says, whatever the player asked for, and asks for nothing in the player's name.
#pragma once
#include <chrono>
#include <thread>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace pm {
inline void ShortWait(std::chrono::microseconds time = std::chrono::milliseconds(1))
{
#if defined(_WIN32) && defined(CREATE_WAITABLE_TIMER_HIGH_RESOLUTION)
    if (const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_MODIFY_STATE | SYNCHRONIZE)) {
        LARGE_INTEGER due; due.QuadPart = -10 * time.count();   // in 100 ns, from now
        const bool waited = SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE) && WaitForSingleObject(timer, INFINITE) == WAIT_OBJECT_0;
        CloseHandle(timer);
        if (waited) return;
    }
#endif
    std::this_thread::sleep_for(time);
}
}  // namespace pm
