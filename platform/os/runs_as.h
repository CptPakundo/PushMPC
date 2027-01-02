// A thread that works for another one, which waits for it (base/bounded_calls.h): it runs at that one's priority from here on. Else a call that a player makes on a thread above the ordinary
// ones waits its turn behind them. On Linux and the Mac a thread starts as the one that made it, and players raise none that calls an engine.
// Test: tests/contract/calls.cpp
#pragma once
#include <type_traits>
#ifdef _WIN32
#include "win.h"
#endif

namespace pm {

template <class Thread> void RunsAs(Thread& worker)
{
#ifdef _WIN32
    if constexpr (std::is_pointer_v<typename Thread::native_handle_type>)   // a compiler whose threads are not Windows' own handles: as it is
        if (const int mine = GetThreadPriority(GetCurrentThread()); mine != THREAD_PRIORITY_ERROR_RETURN && mine != GetThreadPriority(worker.native_handle())) SetThreadPriority(worker.native_handle(), mine);
#else
    (void)worker;
#endif
}

}  // namespace pm
