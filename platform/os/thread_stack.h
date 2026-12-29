// Where another thread of this process stands (its return addresses), read without ever waiting for it. While the thread is suspended its
// registers and its stack are only copied; the walk runs on the copy after the thread goes on. A walk of a suspended thread can stop both for
// good: RtlLookupFunctionEntry waits for the lock the loader holds while a DLL comes or goes, and the suspended thread may hold it (HANG1).
// The process heap is locked from the stop to the resume: ExitProcess takes that lock before it ends every other thread, so the reader cannot
// be ended while it has a thread suspended (nobody else would resume it).
#pragma once
#if defined(_WIN32) && defined(_M_X64)
#include "win.h"
#include <cstring>
#include <memory>
#include <vector>

namespace pm {
namespace detail {
inline bool CopyStopped(HANDLE th, CONTEXT& c, DWORD64* to, DWORD64 bytes, DWORD64 top)   // to = null: the registers only
{
    const HANDLE heap = GetProcessHeap();
    if (!HeapLock(heap)) return false;
    bool ok = SuspendThread(th) != DWORD(-1);
    if (!ok) { HeapUnlock(heap); return false; }
    ok = GetThreadContext(th, &c) != FALSE;   // returns once the thread really stands
    if (ok && to) { ok = c.Rsp < top && top - c.Rsp <= bytes; if (ok) std::memcpy(to, reinterpret_cast<const void*>(c.Rsp), top - c.Rsp); }
    ResumeThread(th);
    HeapUnlock(heap);
    return ok;
}
inline int WalkCopy(CONTEXT c, DWORD64 low, DWORD64 high, DWORD64* pcs, int max)   // the x64 unwind data of each frame, inside the copy only
{
    int n = 0;
    __try {
        while (n < max && c.Rip && c.Rsp >= low && c.Rsp < high) {
            pcs[n++] = c.Rip;
            DWORD64 base = 0, frame = 0; void* handler = nullptr;
            if (const PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(c.Rip, &base, nullptr)) RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, f, &c, &handler, &frame, nullptr);
            else { c.Rip = *reinterpret_cast<DWORD64*>(c.Rsp); c.Rsp += sizeof(DWORD64); }   // a leaf function
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}   // its DLL went meanwhile
    return n;
}
}  // namespace detail

// the innermost `max` return addresses of thread `tid`, the running one first; empty = it cannot be read (gone, or the caller itself)
inline std::vector<DWORD64> ThreadFrames(DWORD tid, int max)
{
    std::vector<DWORD64> pcs(max);
    int n = 0;
    const HANDLE th = tid == GetCurrentThreadId() ? nullptr : OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
    CONTEXT c = {}; c.ContextFlags = CONTEXT_FULL;
    MEMORY_BASIC_INFORMATION m = {};
    // the first stop finds the stack: committed memory up to its top, reserved from AllocationBase on; the second copies it
    if (th && detail::CopyStopped(th, c, nullptr, 0, 0) && VirtualQuery(reinterpret_cast<const void*>(c.Rsp), &m, sizeof m)) {
        const DWORD64 top = DWORD64(m.BaseAddress) + m.RegionSize, bytes = top - DWORD64(m.AllocationBase);
        const auto copy = std::make_unique_for_overwrite<DWORD64[]>(bytes / sizeof(DWORD64));
        if (detail::CopyStopped(th, c, copy.get(), bytes, top)) {
            const DWORD64 from = c.Rsp, used = top - from, shift = DWORD64(copy.get()) - from;
            const auto move = [&](DWORD64& v) { if (v >= from && v < top) v += shift; };   // what points into the stack points into the copy
            for (DWORD64 i = 0; i < used / sizeof(DWORD64); ++i) move(copy[i]);
            for (DWORD64* r = &c.Rax; r <= &c.R15; ++r) move(*r);
            n = detail::WalkCopy(c, DWORD64(copy.get()), DWORD64(copy.get()) + used, pcs.data(), max);
        }
    }
    if (th) CloseHandle(th);
    pcs.resize(n);
    return pcs;
}
}  // namespace pm
#endif
