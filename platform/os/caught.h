// A driver's fault on a thread of ours, for a host that goes on without the engine it came from (base/bounded_calls.h): where a crash would name it, the caller does, by the code, the module and the
// place in it. No destructor on the way has run, so what the engine held is left as it stood; the one thing of the player's own that this thread may hold is given back (OnFault). Only
// where the compiler has Windows' own handling (MSVC): elsewhere a fault ends the program as ever.
// Test: tests/contract/calls.cpp; the player's lock: the bridge's suites
#pragma once
#include <string>
#ifdef _MSC_VER
#include <cstdio>
#include <cstring>
#include "win.h"
#endif

namespace pm {

struct OnFault { void (*give)(void*) = nullptr; void* of = nullptr; static OnFault& Here() { thread_local OnFault here; return here; } };   // platform/core/player_lock.h sets it while this thread has the lock

#ifdef _MSC_VER
namespace fault {
constexpr DWORD kCpp = 0xE06D7363;   // a C++ exception: whoever called catches that
inline int Look(const EXCEPTION_RECORD* r, char* said, size_t size)
{
    if (r->ExceptionCode == kCpp) return EXCEPTION_CONTINUE_SEARCH;
    HMODULE m = nullptr; char path[MAX_PATH] = "";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<const char*>(r->ExceptionAddress), &m)) GetModuleFileNameA(m, path, MAX_PATH);
    const char* const name = std::strrchr(path, '\\');
    std::snprintf(said, size, "0x%08lX at %s+0x%llX", r->ExceptionCode, name ? name + 1 : "no module", static_cast<unsigned long long>(static_cast<const char*>(r->ExceptionAddress) - reinterpret_cast<const char*>(m)));
    return EXCEPTION_EXECUTE_HANDLER;
}
template <class Call> void Net(Call* call, char* said, size_t size) { __try { (*call)(); } __except (Look(GetExceptionInformation()->ExceptionRecord, said, size)) {} }
}  // namespace fault
#endif

// "" = it came back; else the fault and where
template <class Call> std::string Caught(Call&& call)
{
#ifdef _MSC_VER
    char said[MAX_PATH + 64] = ""; fault::Net(&call, said, sizeof said);
    if (OnFault& here = OnFault::Here(); *said && here.give) here.give(here.of);
    return said;
#else
    call(); return {};
#endif
}

}  // namespace pm
