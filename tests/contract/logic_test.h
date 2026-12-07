// logic_test: one program for the contract checks of every logic/ and platform/ module.
// A module is one .cpp in this folder:   LOGIC_MODULE(name) { CHECK(a == b); CHECK_EQ(x, 3); }
// It registers itself; adding a module touches no shared line. Run: logic_test [--module <name>] [--list]
#pragma once
#include <cstdio>
#include <sstream>
#include <string>

namespace logic_test {
struct Counts { int checks = 0, failed = 0; bool silent = false; };
using ModuleFn = void (*)(Counts&);
bool Register(const char* name, ModuleFn fn);   // logic_test.cpp

inline void Report(Counts& c, bool ok, const char* expr, const char* file, int line, const std::string& detail = {}) {
    ++c.checks;
    if (ok) return;
    ++c.failed;
    if (!c.silent) std::printf("  FAIL %s:%d: %s%s%s\n", file, line, expr, detail.empty() ? "" : "  ", detail.c_str());
}
template <class A, class B> std::string Pair(const A& a, const B& b) {
    std::ostringstream s; s << "(got " << a << ", want " << b << ")"; return s.str();
}
}  // namespace logic_test

#define LOGIC_MODULE(name)                                                                   \
    static void logic_module_##name(logic_test::Counts& lt_counts_);                        \
    static const bool logic_module_reg_##name = logic_test::Register(#name, logic_module_##name); \
    static void logic_module_##name(logic_test::Counts& lt_counts_)
#define CHECK(cond) logic_test::Report(lt_counts_, static_cast<bool>(cond), #cond, __FILE__, __LINE__)
#define CHECK_EQ(a, b) logic_test::Report(lt_counts_, (a) == (b), #a " == " #b, __FILE__, __LINE__, logic_test::Pair((a), (b)))
