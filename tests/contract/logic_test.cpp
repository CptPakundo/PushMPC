// The one runner's main (logic_test.h), portable: runs every registered module, the one named by --module, or all but those named by --but; its lines
// carry the program's own name (logic_test, engine_test, gpu_test). Exit code 0 only when at least one check ran (or a
// module was skipped) and none failed; an unknown module name, or a run with no checks, is an error (a filter that
// matches nothing must not pass); --require: a skipped module fails the run.
#define _CRT_SECURE_NO_WARNINGS   // std::getenv
#include "logic_test.h"
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <vector>

namespace logic_test {
static std::map<std::string, ModuleFn>& Modules() { static std::map<std::string, ModuleFn> m; return m; }
bool Register(const char* name, ModuleFn fn) { return Modules().emplace(name, fn).second; }
static std::map<std::string, ToolFn>& Tools() { static std::map<std::string, ToolFn> m; return m; }
bool RegisterTool(const char* name, ToolFn fn) { return Tools().emplace(name, fn).second; }
static std::map<std::string, std::pair<std::string, bool>> g_options;   // --key value, and whether a module read it
std::string Option(const char* key) { auto o = g_options.find(key); return o == g_options.end() ? "" : (o->second.second = true, o->second.first); }
static std::string g_exeDir;   // the program's folder, with its separator: the references are copied there by the build

std::string OneLine(std::string text) {
    while (text.ends_with('\n')) text.pop_back();
    for (size_t at; (at = text.find('\n')) != text.npos;) text.replace(at, 1, " | ");
    return text;
}
static std::string Skips(const Counts& c) { return c.skipped ? ", " + std::to_string(c.skipped) + " skipped" : std::string(); }   // Skip(): on the result line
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
    const std::string ref = std::string(leaf) + ".ref.txt", out = g_exeDir + leaf, now = groupFields ? Digest(text, groupFields) : text;
    std::ofstream(out + ".out.txt", std::ios::binary) << text;
    if (groupFields) std::ofstream(out + ".digest.txt", std::ios::binary) << now;
    const char* env = std::getenv(refEnv);
    std::ifstream f(env && *env ? std::string(env) : g_exeDir + ref, std::ios::binary);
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
    Report(c, f && r == now, (std::string(leaf) + " == " + ref).c_str(), src, line, !f ? "(no reference file beside the exe; this run: " + full
           : "(" + std::to_string(differ) + (groupFields ? " groups differ, all in .digest.txt; every row: " : " lines differ; this run: ") + full);
}
}  // namespace logic_test

int main(int argc, char** argv) {
    using namespace logic_test;
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // a run that is cut says how far it came
    g_exeDir = std::filesystem::absolute(argv[0]).parent_path().string() + "/";   // callers start it by its path
    std::string self = argv[0];   // the program's name: no folder, no .exe
    self = self.substr(self.find_last_of("\\/") + 1);
    if (self.ends_with(".exe")) self.resize(self.size() - 4);
    const char* me = self.c_str();
    const char* only = nullptr;
    std::set<std::string> but;   // run-tests.py runs these beside this process (a suite's "apart")
    bool require = false;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--list")) {
            for (auto& m : Modules()) std::printf("%s\n", m.first.c_str());
            for (auto& t : Tools()) std::printf("tool %s\n", t.first.c_str());
            return 0;
        }
        if (!std::strcmp(argv[i], "--tool") && i + 1 < argc) {   // the rest of the line belongs to the tool
            auto t = Tools().find(argv[i + 1]);
            if (t == Tools().end()) { std::printf("%s: no tool named '%s' (see --list)\n", me, argv[i + 1]); return 2; }
            return t->second(argc - i - 2, argv + i + 2);
        }
        if (!std::strcmp(argv[i], "--module") && i + 1 < argc) { only = argv[++i]; continue; }
        if (!std::strcmp(argv[i], "--but") && i + 1 < argc) { but.insert(argv[++i]); continue; }
        if (!std::strcmp(argv[i], "--require")) { require = true; continue; }
        if (!std::strncmp(argv[i], "--", 2) && i + 1 < argc) { g_options[argv[i] + 2] = { argv[i + 1], false }; ++i; continue; }
        std::printf("usage: %s [--module <name>] [--but <name>]... [--list] [--require] [--<key> <value>]... | --tool <name> [args]\n", me);
        return 2;
    }
    std::set<std::string> named = but; if (only) named.insert(only);
    for (auto& n : named) if (!Modules().count(n)) { std::printf("%s: no module named '%s' (see --list)\n", me, n.c_str()); return 2; }
    Counts total;
    for (auto& m : Modules()) {
        if ((only && m.first != only) || but.count(m.first)) continue;
        Counts c;
        m.second(c);
        std::printf("[%s] %d checks, %d failed%s\n", m.first.c_str(), c.checks, c.failed, Skips(c).c_str());
        total.checks += c.checks; total.failed += c.failed; total.skipped += c.skipped;
    }
    for (auto& o : g_options)
        if (!only && !o.second.second) { std::printf("%s: no module reads --%s\n", me, o.first.c_str()); return 2; }
    std::printf("%s: %d checks, %d failed%s%s\n", me, total.checks, total.failed, Skips(total).c_str(), require && total.skipped ? " (--require: a skip fails)" : "");
    if (total.checks == 0 && !total.skipped) { std::printf("%s: no check ran\n", me); return 3; }
    return total.failed || (require && total.skipped) ? 1 : 0;
}
