// logic/auto/quality.h - how close each method comes to the truth: the reader of the quality file (schema/auto/quality.json, where its fields are
// explained) and what a plan takes from it: classes, and the faults a way shows. Two ways of one class show no visible difference, so frames and cost decide between them.
// A class depends on the file and the kind of film alone, never on the card. The user's own file of the same form wins, way by way. Pure: no I/O.
#pragma once
#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>
#include "../json.h"
#include "first_costs.h"   // InEffect
#include "quality_builtin.h"

namespace pm::quality {

// a way is named "<provider>/<level>" (types.json's provider; its level's word), "<provider>" where it has one level only
inline std::string WayId(const std::string& method, const std::string& level) { return level.empty() ? method : method + "/" + level; }

// what one kind of method is compared by: the block of a preset's order, and the measures, the first to decide first. read: the number's place in a score
// ("clock.dB"); step: from where on a difference shows; only: the fields a score must have to count for it. limits: what may not go beyond `from`: a class
// lower for every whole step over it. complete: the cases whose scores count.
// words: in place of the measures, the sorts of method (Row.is), the better one first; asOther: the methods that count as the best other one offered
struct Measure { std::string read; bool lower = false; double step = 0, from = 0; std::vector<std::pair<std::string, std::string>> only; };
struct Kind { std::string kind, block; std::vector<Measure> measures, limits; std::vector<std::string> complete, words, asOther; };
// a case: "<kind of film>/<times larger>/<bitrate>" ("game/2/low"); what is not known or does not matter stays empty or is left out ("game")
inline std::string CaseOf(const std::string& film, const std::string& scale, const std::string& bitrate)
{
    std::string c = film + "/" + scale + "/" + bitrate;
    return c.erase(c.find_last_not_of('/') + 1);
}
// how many times larger, as the cases write it: to a tenth ("2" also for 804 lines shown on 1600)
inline std::string Larger(double times) { const long n = std::lround(times * 10); return std::to_string(n / 10) + (n % 10 ? "." + std::to_string(n % 10) : ""); }
// is `is` one of the cases `of` speaks of? orUnknown: also where `is` does not say
inline bool Within(const std::string& is, const std::string& of, bool orUnknown = false)
{
    for (size_t i = 0, o = 0; o < of.size();) {
        const size_t ie = std::min(is.find('/', i), is.size()), oe = std::min(of.find('/', o), of.size());
        const std::string a = is.substr(i, ie - i), b = of.substr(o, oe - o);
        if (!b.empty() && a != b && !(orUnknown && a.empty())) return false;
        i = std::min(ie + 1, is.size()); o = oe + 1;
    }
    return true;
}
struct Score { std::string of; std::map<std::string, double> numbers; std::map<std::string, std::string> fields; };   // of: its case
// above: the user's eye, over any score; fault: what is seen to be wrong with it (film: the cases it is about, "": every one); byHand: Auto never takes it there, the user can. like / before: a marked stand-in, which counts where the way has no score that counts
struct Eye { std::string way, film; };
struct Row { std::string way, kind, is, like, before; std::vector<Score> scores; std::vector<Eye> above, fault, byHand; };
// the classes of one block for one case, the worst = 1. A way that is not in it stands nowhere in the file
using Classes = std::map<std::string, int>;
// made: the classes by block and case of the file in effect (Install)
struct File { std::vector<Kind> kinds; std::vector<Row> rows; std::string err; std::map<std::pair<std::string, std::string>, Classes> made; };

inline void Numbers(const JValue& v, const std::string& at, std::map<std::string, double>& to)
{
    if (v.type == JValue::Number) to[at] = v.n;
    for (const auto& [key, x] : v.o) Numbers(x, at.empty() ? key : at + "." + key, to);
}
inline File Read(const std::string& text = builtin::kQuality)
{
    File f; JValue v;
    const auto list = [](const JValue& o, const char* k) -> const std::vector<JValue>& { static const std::vector<JValue> none; const JValue* l = o.get(k); return l ? l->a : none; };
    if (!JsonParse(text, v, f.err)) return f;
    if (v.str("format") != "1") { f.err = "not a quality file this version reads"; return f; }
    for (const JValue& k : list(v, "kinds")) {
        Kind x; x.kind = k.str("kind"); x.block = k.str("block");
        for (auto* to : { &x.measures, &x.limits }) for (const JValue& m : list(k, to == &x.limits ? "limits" : "measures")) {
            const auto number = [&](const char* at) { const JValue* n = m.get(at); return n && n->type == JValue::Number ? n->n : 0; };
            Measure y{ m.str("read"), m.str("better") == "lower", number("step"), number("from"), {} };
            if (const JValue* only = m.get("only")) for (const auto& [key, want] : only->o) y.only.push_back({ key, want.s });
            if (y.read.empty() || !(y.step > 0) || m.str("source").empty()) f.err = "kind \"" + x.kind + "\": a measure needs its place in a score, a step above 0 and where the step comes from";
            to->push_back(std::move(y));
        }
        for (const JValue& c : list(k, "complete")) x.complete.push_back(c.s);
        for (const JValue& c : list(k, "words")) x.words.push_back(c.s);
        for (const JValue& c : list(k, "asOther")) x.asOther.push_back(c.s);
        if (x.kind.empty() || x.block.empty()) f.err = "kind \"" + x.kind + "\" needs a block";
        if (!f.err.empty()) return f;
        f.kinds.push_back(std::move(x));
    }
    for (const JValue& r : list(v, "rows")) {
        Row x; x.kind = r.str("kind"); x.is = r.str("is"); x.like = r.str("like"); x.before = r.str("before"); x.way = r.str("way");
        if (x.way.empty()) { const std::string m = r.str("method"); x.way = WayId(m.substr(m.rfind('/') + 1), r.str("level")); }   // "<part>/<id>": the engine part's method
        for (const JValue& s : list(r, "scores")) if (const JValue* n = s.get("score")) {
            Score y{ CaseOf(s.str("film"), s.str("scale"), s.str("bitrate")), {}, {} };
            Numbers(*n, {}, y.numbers);
            for (const auto& [key, field] : s.o) y.fields[key] = s.str(key.c_str());
            x.scores.push_back(std::move(y));
        }
        for (const JValue& a : list(r, "above")) x.above.push_back({ a.str("way"), a.str("film") });
        for (const auto& [word, to] : { std::pair{ "fault", &x.fault }, { "byHand", &x.byHand } }) for (const JValue& b : list(r, word)) to->push_back({ {}, b.str("film") });
        const auto same = std::find_if(f.rows.begin(), f.rows.end(), [&](const Row& o) { return o.way == x.way; });   // one method in two engine parts: one way
        if (same == f.rows.end()) f.rows.push_back(std::move(x)); else same->scores.insert(same->scores.end(), x.scores.begin(), x.scores.end());
    }
    return f;
}
// `own`'s kinds and ways stand in place of the same ones of `f` (a way that does not say its sort keeps the one it had); a file that cannot be read changes nothing
inline File Over(File f, File own)
{
    if (!own.err.empty()) { f.err = own.err; return f; }
    const auto put = [](auto& to, const auto& from, auto name) { for (const auto& x : from) { const auto same = [&](const auto& y) { return name(y) == name(x); };
        const auto at = std::find_if(to.begin(), to.end(), same); if (at != to.end()) *at = x; else to.push_back(x); } };
    for (Row& r : own.rows) for (const Row& was : f.rows) if (r.is.empty() && was.way == r.way) r.is = was.is;
    put(f.kinds, own.kinds, [](const Kind& k) { return k.kind + " " + k.block; });
    put(f.rows, own.rows, [](const Row& r) { return r.way; });
    return f;
}

inline bool Counts(const Score& s, const std::vector<std::string>& cases) { return std::any_of(cases.begin(), cases.end(), [&](const std::string& c) { return Within(s.of, c); }); }
// a way's number in one measure over the scores of the cases that count (none: the worst there is)
inline double NumberOf(const Row& r, const Measure& m, const std::vector<std::string>& cases)
{
    double sum = 0; int n = 0;
    for (const Score& s : r.scores) {
        const auto x = s.numbers.find(m.read);
        const bool counts = x != s.numbers.end() && Counts(s, cases)
            && std::all_of(m.only.begin(), m.only.end(), [&](const auto& w) { const auto f = s.fields.find(w.first); return f != s.fields.end() && f->second == w.second; });
        if (counts) sum += m.lower ? -x->second : x->second, ++n;
    }
    return n ? sum / n : -std::numeric_limits<double>::infinity();
}
// sorts ways into classes by the measures from `at` on, best first: a class is never wider than one step, measured from its best
inline void Split(std::vector<const Row*> ways, const Kind& k, size_t at, const std::vector<std::string>& cases, std::vector<std::vector<const Row*>>& out)
{
    if (at == k.measures.size()) { out.push_back(std::move(ways)); return; }
    const auto number = [&](const Row* r) { return NumberOf(*r, k.measures[at], cases); };
    std::stable_sort(ways.begin(), ways.end(), [&](const Row* a, const Row* b) { return number(a) > number(b); });
    for (size_t i = 0, n; i < ways.size(); i = n) {
        for (n = i + 1; n < ways.size() && (number(ways[n]) == number(ways[i]) || number(ways[i]) - number(ways[n]) <= k.measures[at].step); ++n) {}
        Split({ ways.begin() + std::ptrdiff_t(i), ways.begin() + std::ptrdiff_t(n) }, k, at + 1, cases, out);
    }
}
// Split's classes, and each way as many lower as it stands whole steps beyond the limits
inline std::vector<std::vector<std::string>> Sorted(std::vector<const Row*> ways, const Kind& k, const std::vector<std::string>& cases)
{
    constexpr double kRounding = 1e-9;
    std::vector<std::vector<const Row*>> split; Split(std::move(ways), k, 0, cases, split);
    std::map<size_t, std::vector<std::string>> at;
    for (size_t i = 0; i < split.size(); ++i) for (const Row* r : split[i]) {
        size_t to = i;
        for (const Measure& m : k.limits) if (const double x = NumberOf(*r, m, cases); std::isfinite(x)) to += size_t(std::max(0.0, std::floor((m.lower ? -x - m.from : m.from - x) / m.step + kRounding)));
        at[to].push_back(r->way);
    }
    std::vector<std::vector<std::string>> out;
    for (auto& [place, of] : at) out.push_back(std::move(of));
    return out;
}

// what a question's case says beyond the film, only as far as the scores that count ask for it
inline std::string Asked(const File& f, const std::string& block, const std::string& is)
{
    const bool more = std::any_of(f.kinds.begin(), f.kinds.end(), [&](const Kind& k) { return k.block == block && std::any_of(k.complete.begin(), k.complete.end(), [](const std::string& c) { return c.find('/') != c.npos; }); });
    return more ? is : is.substr(0, is.find('/'));
}
// `is`: the case in question; what it does not say: every complete one
inline Classes ClassesOf(const File& f, const std::string& block, const std::string& is)
{
    if (const auto i = f.made.find({ block, Asked(f, block, is) }); i != f.made.end()) return i->second;
    std::vector<std::vector<std::string>> order;   // best first; one entry = one class
    const auto at = [&](const std::string& way) { size_t i = 0; while (i < order.size() && std::find(order[i].begin(), order[i].end(), way) == order[i].end()) ++i; return i; };
    for (const Kind& k : f.kinds) if (k.block == block) {
        for (const std::string& word : k.words) { order.push_back({}); for (const Row& r : f.rows) if (r.kind == k.kind && r.is == word) order.back().push_back(r.way); }
        if (!k.words.empty()) continue;
        std::vector<std::string> cases = k.complete;
        std::erase_if(cases, [&](const std::string& c) { return !Within(is, c, true); });
        const auto mine = [&](const Row& r) { return r.kind == k.kind; };
        const auto scored = [&](const Row& r) { return std::any_of(r.scores.begin(), r.scores.end(), [&](const Score& s) { return Counts(s, cases); }); };
        std::vector<const Row*> ways;
        for (const Row& r : f.rows) if (mine(r) && scored(r)) ways.push_back(&r);
        if (!ways.empty()) order = Sorted(std::move(ways), k, cases);
        // `way` shows better than `other`: of one class the other one drops a class; from below it (or without a score) the way comes to stand above it
        const auto above = [&](const std::string& way, const std::string& other) {
            const size_t to = at(other), from = at(way);
            if (to == order.size() || from < to) return;
            const bool one = from == to; const std::string& goes = one ? other : way;
            if (from < order.size()) order[from].erase(std::find(order[from].begin(), order[from].end(), goes));
            order.insert(order.begin() + std::ptrdiff_t(to + one), { goes });
        };
        for (const Row& r : f.rows) if (mine(r) && !scored(r) && !r.before.empty()) { if (at(r.before) == order.size()) order.push_back({ r.before }); above(r.way, r.before); }   // a chain is named from its worst up
        for (const Row& r : f.rows) if (mine(r)) for (const Eye& a : r.above) if (Within(is, a.film)) above(r.way, a.way);
        for (const Row& r : f.rows) if (mine(r) && !scored(r) && !r.like.empty()) if (const size_t i = at(r.like); i < order.size()) order[i].push_back(r.way);
    }
    order.erase(std::remove_if(order.begin(), order.end(), [](const auto& c) { return c.empty(); }), order.end());
    Classes out;
    for (size_t i = 0; i < order.size(); ++i) for (const std::string& way : order[i]) out[way] = int(order.size() - i);
    return out;
}
// does this method count in that block as the best other one offered?
inline bool AsOther(const File& f, const std::string& block, const std::string& method)
{
    return std::any_of(f.kinds.begin(), f.kinds.end(), [&](const Kind& k) { return k.block == block && std::find(k.asOther.begin(), k.asOther.end(), method) != k.asOther.end(); });
}
// does this way carry that mark in that case?
inline bool Marked(const File& f, std::vector<Eye> Row::* mark, const std::string& method, const std::string& level, const std::string& is)
{
    const std::string id = WayId(method, level);
    return std::any_of(f.rows.begin(), f.rows.end(), [&](const Row& r) { return (r.way == id || r.way == method) && std::any_of((r.*mark).begin(), (r.*mark).end(), [&](const Eye& e) { return Within(is, e.film); }); });
}
// does it show a fault?
inline bool Faulty(const File& f, const std::string& method, const std::string& level, const std::string& is) { return Marked(f, &Row::fault, method, level, is); }
// does it run only where the user picks it?
inline bool ByHand(const File& f, const std::string& method, const std::string& level, const std::string& is) { return Marked(f, &Row::byHand, method, level, is); }

// the file in effect: the copy built in until a loader installs one (first_costs.h InEffect)
inline constexpr const char* kFilms[] = { "", "drawn", "cg", "camera", "game" };   // the kinds of film a plan asks for
inline File Ready(File f) { f.made.clear(); for (const Kind& k : f.kinds) for (const char* film : kFilms) f.made[{ k.block, film }] = ClassesOf(f, k.block, film); return f; }
inline first::InEffect<File>& Reg() { static first::InEffect<File> r; return r; }
inline const File& Install(File f) { return Reg().Install(Ready(std::move(f))); }
inline const File& Current() { return Reg().Current([] { return Ready(Read()); }); }

}  // namespace pm::quality
