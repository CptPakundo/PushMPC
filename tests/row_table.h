// row_table.h: the one reader of the tests' row tables (tests/data/*.txt): a row is "<id> <rule> <input> = <expected>", a line
// starting with '#' is a comment. The held-frame contract (data/held.txt, contract/held.cpp) and the routes' output table
// (data/route_output.txt, one program per route) read their rows through it. A program finds a table in data/ beside its own
// exe, where the build puts tests/data (cmake/test_data.cmake), so a copied program carries its tables and never reads the
// source tree it was built from.
#pragma once
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <map>
#include <sstream>
#include <string>
#if defined(_WIN32)
extern "C" __declspec(dllimport) unsigned long __stdcall GetModuleFileNameA(struct HINSTANCE__* module, char* path, unsigned long size);
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#else
#include <unistd.h>
#endif

namespace rows {

// <this program's folder>/data/<leaf>
inline std::string Table(const std::string& leaf)
{
    char p[4096] = {};
#if defined(_WIN32)
    GetModuleFileNameA(nullptr, p, sizeof p);
#elif defined(__APPLE__)
    uint32_t n = sizeof p;
    if (_NSGetExecutablePath(p, &n) != 0) p[0] = 0;
#else
    if (readlink("/proc/self/exe", p, sizeof p - 1) < 0) p[0] = 0;
#endif
    const std::string exe = p;
    return exe.substr(0, exe.find_last_of("\\/") + 1) + "data/" + leaf;
}

// each(line, its line number) for every line that is not blank or a '#' comment (CR dropped); -1 and a FAIL line naming the
// table when it cannot be opened
template <class Each> int Lines(const std::string& path, Each each)
{
    std::ifstream f(path);
    if (!f) { std::printf("FAIL %s: no table\n", path.c_str()); return -1; }
    int n = 0, at = 0;
    for (std::string line; std::getline(f, line);) {
        ++at;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        each(line, at);
        ++n;
    }
    return n;
}

// a program's names: each stands for a constant of its code (a unit, a limit), so a row follows the constant
using Names = std::map<std::string, double>;
inline double Quantity(const std::string& q, const Names& names);

// a row's cells: `>>` reads a fixed column, and one that is not there ("missing column", at the row's end) or not of its
// type ("bad cell") marks the row, so it never reads as 0; Next() reads the rest of the row (a loop: its output count shows an
// omission); Lead() and Qty() read a cell's own parts. Out(got) is the first mark, else got.
struct Cells {
    std::istringstream s;
    std::string bad;
    explicit Cells(const std::string& text) : s(text) {}
    void Mark(const std::string& why) { if (bad.empty()) bad = why; }
    template <class T> Cells& operator>>(T& v) { if (!(s >> v)) Mark(s.eof() ? "missing column" : "bad cell"); return *this; }
    template <class T> bool Next(T& v) { return bool(s >> v); }
    double Lead(const std::string& cell) { char* e = nullptr; const double v = std::strtod(cell.c_str(), &e); if (e == cell.c_str()) Mark(cell.empty() ? "missing column" : "bad cell"); return v; }
    double Qty(const std::string& cell, const Names& names) { const double v = Quantity(cell, names); if (v != v) Mark(cell.empty() ? "missing column" : "no unit in '" + cell + "'"); return v == v ? v : 0; }
    std::string Out(const std::string& got) const { return bad.empty() ? got : bad; }
};

struct Row { std::string id, rule, want; Cells& in; int line; };

// each(row) for every row whose id starts with prefix; returns the rows read (0: no such row, -1: no table)
template <class Each> int ForEach(const std::string& path, const std::string& prefix, Each each)
{
    int n = 0;
    const int read = Lines(path, [&](const std::string& line, int at) {
        if (line.compare(0, prefix.size(), prefix) != 0) return;
        const size_t eq = line.find(" = ");
        Cells in(line.substr(0, eq));
        std::string id, rule;
        in >> id >> rule;
        Row r{id, rule, eq == std::string::npos ? std::string("(no ' = ')") : line.substr(eq + 3), in, at};
        each(r);
        ++n;
    });
    return read < 0 ? -1 : n;
}

// "<n><name>[+|-<n><name>]..." (n omitted: 1) -> the sum of n x the name's value; NaN when a term has no known name (a bare
// number), so a quantity column carries its unit in every row
inline double Quantity(const std::string& q, const Names& names)
{
    double sum = 0;
    for (size_t i = 0; i < q.size();) {
        const double sign = q[i] == '-' ? -1 : 1;
        if (q[i] == '+' || q[i] == '-') ++i;
        size_t used = 0;
        const char c = i < q.size() ? q[i] : 0;
        const double n = c >= '0' && c <= '9' ? std::stod(q.substr(i), &used) : 1;
        const size_t end = q.find_first_of("+-", i += used);
        const auto it = names.find(q.substr(i, end == std::string::npos ? end : end - i));
        if (it == names.end()) return std::numeric_limits<double>::quiet_NaN();
        sum += sign * n * it->second;
        i = end == std::string::npos ? q.size() : end;
    }
    return q.empty() ? std::numeric_limits<double>::quiet_NaN() : sum;
}
inline std::string Num(double v) { char b[32]; std::snprintf(b, sizeof b, "%.17g", v); return b; }   // reads back as the same double

// rule(row) -> the output text, against the expected text where each quantity of the program's names is put in as its
// value (Num); prints "FAIL <path>:<line> <id>: ..." per differing row and fails on no rows; returns the failures. An empty
// expected text is a red row ("empty expect"): no column of a table expects nothing, so a rule that prints nothing never passes
template <class Rule> int Check(const std::string& path, const std::string& prefix, Rule rule, const Names& names = {})
{
    int fails = 0;
    const int n = ForEach(path, prefix, [&](Row& r) {
        std::istringstream w(r.want);
        std::string want;
        for (std::string t; w >> t;) { const double v = Quantity(t, names); want += (want.empty() ? "" : " ") + (v == v ? Num(v) : t); }
        const std::string got = want.empty() ? "empty expect" : r.in.Out(rule(r));
        if (got != want) { ++fails; std::printf("FAIL %s:%d %s: got '%s', want '%s'\n", path.c_str(), r.line, r.id.c_str(), got.c_str(), want.c_str()); }
    });
    if (n <= 0) { ++fails; std::printf("FAIL %s: no rows of '%s'\n", path.c_str(), prefix.c_str()); }
    std::printf("%s: %d rows of '%s', %d failed\n", path.c_str(), n, prefix.c_str(), fails);
    return fails;
}

}  // namespace rows
