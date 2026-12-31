// The one test runner (logic_test.cpp, portable): logic_test, one program for the contract checks of every logic/ and
// platform/ module, and each route's engine test (tests/e2e) link it. A module is one .cpp in this folder (or a block of an
// e2e test):   LOGIC_MODULE(name) { CHECK(a == b); CHECK_EQ(x, 3); CHECK_MSG(ok, "printf %s", detail); }
// It registers itself; adding a module touches no shared line. Run: <program> [--module <name>] [--list] [--require] [--<key> <value>]...
// A module that cannot run here (no device) calls Skip(lt_counts_, why) and returns; --require makes a skip a failure.
// A module's own argument: Option("key") is the value of --key <value> ("" when absent); after a run of every module, a
// pair no module read fails the run (exit 2), so a mistyped name cannot pass.
// A module may also offer a data tool (no checks, e.g. a replay of recorded samples through its rule):
//   LOGIC_TOOL(name) { ...argc/argv... return exit code; }      run: <program> --tool <name> [args]
#pragma once
#include <cstdio>
#include <sstream>
#include <string>
#include "../../base/fmt.h"

namespace logic_test {
struct Counts { int checks = 0, failed = 0, skipped = 0; bool silent = false; };
using pm::Fmt;   // printf-style text (a failing CHECK_MSG's detail)
using ModuleFn = void (*)(Counts&);
bool Register(const char* name, ModuleFn fn);   // logic_test.cpp
using ToolFn = int (*)(int argc, char** argv);
bool RegisterTool(const char* name, ToolFn fn);
std::string Option(const char* key);
// a module's whole text == its committed reference <leaf>.ref.txt, read beside the exe (the build copies it there from the
// folder of `src`; env `refEnv` overrides the path); this run is written beside the exe as <leaf>.out.txt; a failure prints
// the first 5 differing lines and their count (`src` and `line` name the check)
// groupFields > 0: the reference is a digest, one line "<group> <rows> <hash>" per group of rows whose first groupFields
// '/'-separated id fields match (this run's: <leaf>.digest.txt); diff the two builds' .out.txt files for the rows
void Golden(Counts& c, const std::string& text, const char* src, const char* leaf, const char* refEnv, int line, int groupFields = 0);

// a detail of several lines is told on the one line: who shows only the lines with FAIL (scripts/run-tests.py) shows all of it
std::string OneLine(std::string text);   // logic_test.cpp
inline void Report(Counts& c, bool ok, const char* expr, const char* file, int line, const std::string& detail = {}) {
    ++c.checks;
    if (ok) return;
    ++c.failed;
    if (!c.silent) std::printf("  FAIL %s:%d: %s%s%s\n", file, line, expr, detail.empty() ? "" : "  ", OneLine(detail).c_str());
}
// checks that cannot run here (no device, their data not on this PC; a whole module: 1): counted on the module's and the total line and named, never silent
inline void Skip(Counts& c, const std::string& why, int checks = 1) { c.skipped += checks; if (!c.silent) std::printf("  skipped %d: %s\n", checks, why.c_str()); }
template <class T> std::string Show(const T& v) {   // printable values as text; others (wide strings, structs) as "?"
    if constexpr (requires(std::ostream& o) { o << v; }) { std::ostringstream s; s << v; return s.str(); }
    else return "?";
}
template <class A, class B>   // each operand evaluated once; the text is built only on a failure
void Eq(Counts& c, const A& a, const B& b, const char* expr, const char* file, int line) {
    const bool ok = a == b;
    Report(c, ok, expr, file, line, ok ? std::string() : "(got " + Show(a) + ", want " + Show(b) + ")");
}
}  // namespace logic_test

// logic_test's own rows are compiled as they stand (CMakeLists.txt sets PM_ROWS_AS_WRITTEN): two thirds of its build went into optimizing them (components.cpp: 27 of 31 s), and each row runs
// once. What they call was defined before them and is optimized as in the product. MSVC alone: the pragma holds for the functions defined from there to the end of the file
#if defined(PM_ROWS_AS_WRITTEN) && defined(_MSC_VER) && !defined(__clang__)
#define PM_ROWS_FROM_HERE __pragma(optimize("", off))
#else
#define PM_ROWS_FROM_HERE
#endif
#define LOGIC_MODULE(name)                                                                   \
    PM_ROWS_FROM_HERE                                                                        \
    static void logic_module_##name(logic_test::Counts& lt_counts_);                        \
    static const bool logic_module_reg_##name = logic_test::Register(#name, logic_module_##name); \
    static void logic_module_##name(logic_test::Counts& lt_counts_)
#define LOGIC_TOOL(name)                                                                     \
    static int logic_tool_##name(int argc, char** argv);                                    \
    static const bool logic_tool_reg_##name = logic_test::RegisterTool(#name, logic_tool_##name); \
    static int logic_tool_##name(int argc, char** argv)
#define CHECK(cond) logic_test::Report(lt_counts_, static_cast<bool>(cond), #cond, __FILE__, __LINE__)
#define CHECK_EQ(a, b) logic_test::Eq(lt_counts_, (a), (b), #a " == " #b, __FILE__, __LINE__)
// the detail (printf arguments) is formatted only when the check fails
#define CHECK_MSG(cond, ...) do { const bool lt_ok_ = static_cast<bool>(cond); \
    logic_test::Report(lt_counts_, lt_ok_, #cond, __FILE__, __LINE__, lt_ok_ ? std::string() : logic_test::Fmt(__VA_ARGS__)); } while (0)
