// tests/support/grain_film.h: a drawn film whose grain the meter can read (logic/picture/grain_meter.h): several bands of light, detail firm enough that the meter's
// motion search holds on to it, all of it moving by whole pixels; at least 640 x 480, since the meter leaves 96 pixels at each edge. Few pictures make a long film: it goes there and back again
#pragma once
#include <cmath>
#include <cstdint>
#include <cstdlib>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#endif

namespace grain_film {
inline constexpr int kW = 640, kH = 480, kDrawn = 40;
inline constexpr double kGrain = 1.25;                      // the deviation to lay over it, in 8-bit codes (5 in 10 bit)
inline double Luma(double picture, int x, int y)              // 8-bit codes
{
    const double u = x - 2.0 * picture, w = y - 1.0 * picture;
    return 128 + 70 * std::sin(0.01 * u + 0.004 * w) + 18 * std::sin(0.11 * u + 0.05 * w) * std::cos(0.07 * w - 0.03 * u);
}
inline size_t At(int64_t shown) { constexpr int64_t kTurn = kDrawn - 1; return size_t(kTurn - std::abs(shown % (2 * kTurn) - kTurn)); }   // which drawn picture the film shows
// how long a player leaves between two pictures while the meter, which has a thread of its own, collects and then works (ms); 0 once it has levels
inline constexpr int64_t kCollects = 45;   // pictures by which it has all it wants for a round
// the meter's thread has the lowest priority, so on a full Windows PC it gets no turn at all: here it has one like every other thread, for how quietly it works is not judged by a film with grain
inline void GiveTurn()
{
#ifdef _WIN32
    const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0); THREADENTRY32 e{}; e.dwSize = sizeof(e);
    for (BOOL more = Thread32First(all, &e); more; more = Thread32Next(all, &e)) if (e.th32OwnerProcessID == GetCurrentProcessId())
        if (const HANDLE t = OpenThread(THREAD_SET_INFORMATION | THREAD_QUERY_INFORMATION, FALSE, e.th32ThreadID)) { if (GetThreadPriority(t) == THREAD_PRIORITY_LOWEST) SetThreadPriority(t, THREAD_PRIORITY_NORMAL); CloseHandle(t); }
    CloseHandle(all);
#endif
}
inline int Pause(int64_t shown, bool measured) { if (!measured && shown % kCollects == 1) GiveTurn(); return measured ? 0 : shown < kCollects ? 10 : 60; }
}  // namespace grain_film
