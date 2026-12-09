// logic_test: one program for the contract checks of every logic/ and platform/ module.
// A module is one .cpp in this folder:   LOGIC_MODULE(name) { CHECK(a == b); CHECK_EQ(x, 3); }
// It registers itself; adding a module touches no shared line. Run: logic_test [--module <name>] [--list]
// A module may also offer a data tool (no checks, e.g. a replay of recorded samples through its rule):
//   LOGIC_TOOL(name) { ...argc/argv... return exit code; }      run: logic_test --tool <name> [args]
#pragma once
#include <cstdio>
#include <sstream>
#include <string>

namespace logic_test {
struct Counts { int checks = 0, failed = 0; bool silent = false; };
using ModuleFn = void (*)(Counts&);
bool Register(const char* name, ModuleFn fn);   // logic_test.cpp
using ToolFn = int (*)(int argc, char** argv);
bool RegisterTool(const char* name, ToolFn fn);
// a module's whole text == its committed reference <leaf>.ref.txt next to `src` (env `refEnv` overrides the path); this run is
// written next to the exe as <leaf>.out.txt; a failure prints the first 5 differing lines and their count (logic_test.cpp).
// groupFields > 0: the reference is a digest, one line "<group> <rows> <hash>" per group of rows whose first groupFields
// '/'-separated id fields match (this run's: <leaf>.digest.txt); diff the two builds' .out.txt files for the rows
void Golden(Counts& c, const std::string& text, const char* src, const char* leaf, const char* refEnv, int line, int groupFields = 0);

inline void Report(Counts& c, bool ok, const char* expr, const char* file, int line, const std::string& detail = {}) {
    ++c.checks;
    if (ok) return;
    ++c.failed;
    if (!c.silent) std::printf("  FAIL %s:%d: %s%s%s\n", file, line, expr, detail.empty() ? "" : "  ", detail.c_str());
}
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

#define LOGIC_MODULE(name)                                                                   \
    static void logic_module_##name(logic_test::Counts& lt_counts_);                        \
    static const bool logic_module_reg_##name = logic_test::Register(#name, logic_module_##name); \
    static void logic_module_##name(logic_test::Counts& lt_counts_)
#define LOGIC_TOOL(name)                                                                     \
    static int logic_tool_##name(int argc, char** argv);                                    \
    static const bool logic_tool_reg_##name = logic_test::RegisterTool(#name, logic_tool_##name); \
    static int logic_tool_##name(int argc, char** argv)
#define CHECK(cond) logic_test::Report(lt_counts_, static_cast<bool>(cond), #cond, __FILE__, __LINE__)
#define CHECK_EQ(a, b) logic_test::Eq(lt_counts_, (a), (b), #a " == " #b, __FILE__, __LINE__)
