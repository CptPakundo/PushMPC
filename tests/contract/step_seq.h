#pragma once
#include "logic_test.h"
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <sstream>
#include <string>
#include <vector>

// c05: the window-sequence kind, ONE runner for the stepper's gates that keep state from window to window. A row: subject, id,
// script, want. script: steps split by ';'; a step is an op word, then words, key=value arguments and ?<result> (the step's result
// word must read so); n=<count> repeats it; !<field><relation> (as in want) must hold after every repeat; seeds=<a>[..<b>] runs the
// step (its n repeats) once per seed, the subject's seed() first; a kept relation that breaks names its seed and its repeat. The op
// `want` checks fields mid-script. Numbers are sums (a+bW-c) of numbers and the subject's names. want: field=value, field=lo..hi (1e-9) or field<x (strict; a bound mirroring a product constant names it, C05-17)
// after the last step. An unknown subject, op, word, argument or field, or a missing
// argument, fails the row with its reason (a typo never reads as a default). A new gate is one more subject: its ops and fields, no second reader.
// A module gives its own subjects and rows: SeqRows reports one check per row, RunSeq(subjects, row) runs one.
using SeqName = std::function<bool(const std::string&, double&)>;
inline bool SeqEval(const std::string& x, const SeqName& name, double& out)
{
    out = 0; size_t i = 0;
    while (i < x.size()) {
        double sign = 1; if (x[i] == '+' || x[i] == '-') { sign = x[i] == '-' ? -1 : 1; ++i; }
        const size_t e = x.find_first_of("+-", i + 1 < x.size() ? i + 1 : x.size()); const std::string t = x.substr(i, e == std::string::npos ? std::string::npos : e - i);
        char* end = nullptr; double v = std::strtod(t.c_str(), &end); const std::string rest = end;
        double unit = 1;
        if (end == t.c_str()) v = 1;
        if (!rest.empty() && !name(rest, unit)) return false;
        if (t.empty()) return false;
        out += sign * v * unit; i = e == std::string::npos ? x.size() : e;
    }
    return !x.empty();
}
struct SeqArgs {
    std::vector<std::string> words; std::map<std::string, std::string> kv; std::map<std::string, bool> read; std::vector<bool> used; std::string bad; SeqName name;
    bool Flag(const std::string& w) { for (size_t i = 0; i < words.size(); ++i) if (words[i] == w) { used[i] = true; return true; } return false; }
    std::string Word() { for (size_t i = 0; i < words.size(); ++i) if (!used[i]) { used[i] = true; return words[i]; } bad = "a word missing"; return ""; }
    // a required argument (C05-12: missing fails the row); Opt: the one optional read, with its default
    bool Has(const std::string& k) { read[k] = true; if (!kv.count(k) && bad.empty()) bad = "argument '" + k + "' missing"; return kv.count(k) > 0; }
    double Opt(const std::string& k, double def) { read[k] = true; double v = def; if (kv.count(k) && !SeqEval(kv[k], name, v)) bad = "number '" + kv[k] + "'"; return v; }
    double Num(const std::string& k) { return Has(k) ? Opt(k, 0) : 0; }
};
struct SeqSubject {
    std::map<std::string, std::function<std::string(SeqArgs&)>> ops;   // the step's result word; a bad word sets SeqArgs::bad
    std::map<std::string, std::function<double()>> fields;
    SeqName name = [](const std::string&, double&) { return false; };
    std::function<void(uint32_t)> seed;   // a subject of seeded runs: starts its model over with this seed
};
inline bool SeqRange(const std::string& x, const SeqName& name, double& lo, double& hi)   // v or lo..hi
{
    const size_t dots = x.find("..");
    if (!SeqEval(x.substr(0, dots), name, lo)) return false;
    hi = lo;
    return dots == std::string::npos || (SeqEval(x.substr(dots + 2), name, hi) && lo <= hi);
}
inline std::string SeqFields(const SeqSubject& s, const std::string& want)
{
    std::istringstream ws(want);
    for (std::string kv; ws >> kv;) {
        const size_t e = kv.find_first_of("=<"); const auto f = s.fields.find(kv.substr(0, e)); double v = 0;
        if (e == std::string::npos || f == s.fields.end()) return "unknown field '" + kv + "'";
        const bool less = kv[e] == '<';   // field=v, field=lo..hi, or field<x (strict: a bound that is a product constant, by name)
        const std::string x = kv.substr(e + 1); double hi = 0;
        if (!(less ? SeqEval(x, s.name, v) : SeqRange(x, s.name, v, hi))) return "number '" + kv + "'";
        if (less ? f->second() >= v : f->second() < v - 1e-9 || f->second() > hi + 1e-9) return kv + " reads " + std::to_string(f->second());
    }
    return "";
}
struct SeqRow { std::string subject, id, script, want; };
using SeqSubjects = std::map<std::string, std::function<SeqSubject()>>;
inline std::string RunSeq(const SeqSubjects& subjects, const SeqRow& w)   // "" = the row holds, else why not
{
    const auto f = subjects.find(w.subject);
    if (f == subjects.end()) return "unknown subject '" + w.subject + "'";
    const SeqSubject s = f->second();
    std::istringstream steps(w.script); int k = 0;
    for (std::string st; std::getline(steps, st, ';');) {
        ++k; std::istringstream ts(st); std::string op; ts >> op; SeqArgs a; a.name = s.name; std::vector<std::string> expect, wants; std::string keep;
        for (std::string t; ts >> t;) {
            if (op == "want") wants.push_back(t);
            else if (t[0] == '?') expect.push_back(t.substr(1));
            else if (t[0] == '!') keep += t.substr(1) + " ";
            else if (const size_t e = t.find('='); e != std::string::npos) a.kv[t.substr(0, e)] = t.substr(e + 1);
            else { a.words.push_back(t); a.used.push_back(false); }
        }
        const std::string at = "step " + std::to_string(k) + " (" + op + "): ";
        if (op == "want") { std::string all; for (const auto& x : wants) all += x + " "; const std::string why = SeqFields(s, all); if (!why.empty()) return at + why; continue; }
        const auto o = s.ops.find(op);
        if (o == s.ops.end()) return at + "unknown op";
        std::string res; double seed = 0, last = 0; const int n = int(a.Opt("n", 1)); const bool seeded = a.kv.count("seeds") > 0;
        if (seeded && !s.seed) return at + "no seeds in this subject";
        if (seeded && (a.Has("seeds"), !SeqRange(a.kv["seeds"], s.name, seed, last))) return at + "number '" + a.kv["seeds"] + "'";
        for (; seed <= last; ++seed) {
            if (seeded) s.seed(uint32_t(seed));
            for (int rep = 1; rep <= n; ++rep) {
                res = o->second(a);
                const std::string why = keep.empty() || !a.bad.empty() ? "" : SeqFields(s, keep);
                if (!why.empty()) return at + (seeded ? "seed " + std::to_string(int(seed)) + " " : "") + "step " + std::to_string(rep) + ": " + why;
            }
        }
        for (const auto& [key, v] : a.kv) if (!a.read.count(key)) return at + "unknown argument '" + key + "'";
        for (size_t i = 0; i < a.words.size(); ++i) if (!a.used[i]) return at + "unknown word '" + a.words[i] + "'";
        if (!a.bad.empty()) return at + a.bad;
        if (expect.size() > 1 || (expect.size() == 1 && expect[0] != res)) return at + "result " + res;
    }
    return SeqFields(s, w.want);
}
template <class Rows> void SeqRows(logic_test::Counts& c, const char* module, const SeqSubjects& subjects, const Rows& rows, const char* file, int line)
{
    for (const SeqRow& w : rows) { const std::string why = RunSeq(subjects, w); if (!why.empty()) std::printf("  %s: %s: %s\n", module, w.id.c_str(), why.c_str()); logic_test::Report(c, why.empty(), w.id.c_str(), file, line); }
}
// a small table of one-call rules: the answer and the wanted one, one check per row
struct Rule {
    const char* id; double got, want;
    template <class G, class W> Rule(const char* i, G g, W w) : id(i), got(double(g)), want(double(w)) {}
};
inline void Rules(logic_test::Counts& c, const char* module, const std::vector<Rule>& rules, const char* file, int line)
{
    for (const Rule& r : rules) { if (r.got != r.want) std::printf("  %s: %s: %g, want %g\n", module, r.id, r.got, r.want); logic_test::Report(c, r.got == r.want, r.id, file, line); }
}
