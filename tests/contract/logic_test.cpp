// logic_test main: runs every registered module, or the one named by --module. Exit code 0 only when at least one
// check ran and none failed; an unknown module name, or a run with no checks, is an error (a filter that matches
// nothing must not pass).
#include "logic_test.h"
#include <cstring>
#include <fstream>
#include <windows.h>
#include <map>
#include <vector>

namespace logic_test {
static std::map<std::string, ModuleFn>& Modules() { static std::map<std::string, ModuleFn> m; return m; }
bool Register(const char* name, ModuleFn fn) { return Modules().emplace(name, fn).second; }
static std::map<std::string, ToolFn>& Tools() { static std::map<std::string, ToolFn> m; return m; }
bool RegisterTool(const char* name, ToolFn fn) { return Tools().emplace(name, fn).second; }
// the text with one line per group of rows: "<group> <rows> <FNV-1a 64 of the rows>", groups in order of first appearance
static std::string Digest(const std::string& text, int groupFields) {
    struct Group { std::string id; int rows = 0; unsigned long long hash = 14695981039346656037ull; };
    std::vector<Group> groups; std::map<std::string, size_t> at; std::istringstream in(text); std::string row, out;
    while (std::getline(in, row)) {
        size_t end = 0;
        for (int i = 0; i < groupFields && end != std::string::npos; ++i) end = row.find('/', end + (i > 0));
        const auto [it, isNew] = at.emplace(row.substr(0, end), groups.size());
        if (isNew) groups.push_back({ it->first });
        Group& g = groups[it->second]; ++g.rows;
        for (unsigned char ch : row + '\n') g.hash = (g.hash ^ ch) * 1099511628211ull;
    }
    for (const Group& g : groups) { char b[40]; std::snprintf(b, sizeof b, " %d %016llx\n", g.rows, g.hash); out += g.id + b; }
    return out;
}
void Golden(Counts& c, const std::string& text, const char* src, const char* leaf, const char* refEnv, int line, int groupFields) {
    const std::string s = src, dir = s.substr(0, s.find_last_of("\\/") + 1), ref = std::string(leaf) + ".ref.txt";
    char exe[MAX_PATH] = {}; GetModuleFileNameA(nullptr, exe, MAX_PATH);
    const std::string e = exe, out = e.substr(0, e.find_last_of("\\/") + 1) + leaf, now = groupFields ? Digest(text, groupFields) : text;
    std::ofstream(out + ".out.txt", std::ios::binary) << text;
    if (groupFields) std::ofstream(out + ".digest.txt", std::ios::binary) << now;
    char env[MAX_PATH] = {}; const DWORD n = GetEnvironmentVariableA(refEnv, env, MAX_PATH);
    std::ifstream f(n && n < MAX_PATH ? std::string(env) : dir + ref, std::ios::binary);
    std::string r((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    std::erase(r, '\r');   // a checkout with CRLF line ends reads the same
    int differ = 0;
    std::istringstream want(r), got(now);
    for (std::string a, b; f && r != now;) {   // line by line; a side that has ended reads as empty lines
        const bool more = bool(std::getline(want, a)), any = bool(std::getline(got, b)) || more;
        if (!any) break;
        if (a != b && ++differ <= 5) std::printf("  %s\n    ref %s\n    now %s\n", leaf, a.c_str(), b.c_str());
        a.clear(); b.clear();
    }
    const std::string full = std::string(leaf) + ".out.txt next to the exe)";
    Report(c, f && r == now, (std::string(leaf) + " == " + ref).c_str(), src, line, !f ? "(no reference file; this run: " + full
           : "(" + std::to_string(differ) + (groupFields ? " groups differ, all in .digest.txt; every row: " : " lines differ; this run: ") + full);
}
}  // namespace logic_test

int main(int argc, char** argv) {
    using namespace logic_test;
    const char* only = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--list")) {
            for (auto& m : Modules()) std::printf("%s\n", m.first.c_str());
            for (auto& t : Tools()) std::printf("tool %s\n", t.first.c_str());
            return 0;
        }
        if (!std::strcmp(argv[i], "--tool") && i + 1 < argc) {   // the rest of the line belongs to the tool
            auto t = Tools().find(argv[i + 1]);
            if (t == Tools().end()) { std::printf("logic_test: no tool named '%s' (see --list)\n", argv[i + 1]); return 2; }
            return t->second(argc - i - 2, argv + i + 2);
        }
        if (!std::strcmp(argv[i], "--module") && i + 1 < argc) { only = argv[++i]; continue; }
        std::printf("usage: logic_test [--module <name>] [--list] | --tool <name> [args]\n");
        return 2;
    }
    if (only && !Modules().count(only)) { std::printf("logic_test: no module named '%s' (see --list)\n", only); return 2; }
    Counts total;
    for (auto& m : Modules()) {
        if (only && m.first != only) continue;
        Counts c;
        m.second(c);
        std::printf("[%s] %d checks, %d failed\n", m.first.c_str(), c.checks, c.failed);
        total.checks += c.checks; total.failed += c.failed;
    }
    std::printf("logic_test: %d checks, %d failed\n", total.checks, total.failed);
    if (total.checks == 0) { std::printf("logic_test: no check ran\n"); return 3; }
    return total.failed ? 1 : 0;
}
