// stands_switch.cpp: linked into a test's own copy of a plug-in, never into one that people get (routes/vapoursynth/CMakeLists.txt pushmpc_vs_stands): PUSHMPC_TEST_STANDS="<engine> <call>" makes that call of
// that engine stand on its thread, as in a driver that hangs, until the variable says something else (engines/bounded_engine.h testStands). An open that stands has 1.5 s there.
// PUSHMPC_TEST_CALLS=<file>: each call is a line of it. PUSHMPC_TEST_FAULTS="<engine> <call>" (Windows): it raises a driver's fault
#include "../../base/env.h"
#include "../../engines/bounded_engine.h"
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#ifdef _WIN32
#include "../../platform/os/win.h"
#endif

namespace {
std::string Word(const char* name)   // the process's own: this library's C runtime has a copy
{
#ifdef _WIN32
    char b[512] = {}; pm_env_a(name, b, sizeof(b)); return b;
#else
    return pm_env_str(name);
#endif
}
void Here(const char* engine, const char* call)
{
    const std::string is = std::string(engine) + " " + call;
    if (const std::string calls = Word("PUSHMPC_TEST_CALLS"); !calls.empty()) if (FILE* const f = std::fopen(calls.c_str(), "a")) { std::fprintf(f, "%s\n", is.c_str()); std::fclose(f); }
#ifdef _WIN32
    if (Word("PUSHMPC_TEST_FAULTS") == is) RaiseException(EXCEPTION_ACCESS_VIOLATION, EXCEPTION_NONCONTINUABLE, 0, nullptr);
#endif
    while (Word("PUSHMPC_TEST_STANDS") == is) std::this_thread::sleep_for(std::chrono::milliseconds(5));
}
double OpenMs(const char* engine) { return Word("PUSHMPC_TEST_STANDS") == std::string(engine) + " open" ? 1500 : 0; }
const pm::TestStands here{ Here, OpenMs };
[[maybe_unused]] const bool set = (pm::testStands = &here, true);
}
