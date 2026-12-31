// logic/auto/policy.h - Auto's step policy as data (design of record: notes-lad-ui3, model LAD-UI2 + critique C1-C9).
// Pure code (C++17): no OS, no GPU, no I/O. Parses, validates and formats the two file kinds of schema/auto/:
//   types.json      what CAN move: vendor-generic setting types, per-provider level maps, choice types (engine/vendor),
//                   holds ({ spareMs: "auto" | n }), the picture-loss table (one scalar + source + confidence per row)
//   policy/<id>.json in which order it moves: start (protected most first), down (given up first), up ("mirror" | list),
//                   limits (how far Auto goes on a type, types.json's under a preset's own), holds; segments = step | block (whole setting) | auto (Auto stretch)
// Built-ins and user copies share one format and this one path (embedded bytes: policy_builtin.h). Any error rejects the
// WHOLE file (the caller falls back to the embedded built-in); unknown type ids are kept and round-trip. The evaluator
// (at the end) reads a policy: the stepper walks it with nextDown / nextUp (ladder.h, step/ladder.h); only tests call fill.
#pragma once
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>
#include "../json.h"
#include "costs.h"
#include "policy_builtin.h"   // kFormat, kFormatOldest

namespace pm::policy {

struct Level { std::string id, native; };
// native, label (its name for a user): choice types; methods: the engine parts' methods that do the provider's work under their own ids
struct Impl { std::string provider, native, label; std::vector<Level> levels; bool contextLevels = false; std::vector<std::string> methods; };
struct Type {
    std::string id, kind, onScreen, reach, label, tip;   // kind ordinal | choice; onScreen none | picture | frameRate; reach live | swap
    std::vector<std::string> needs;   // JSON "requires"
    std::vector<std::string> was;     // optional: names older policy files used for this type; read as its id
    std::vector<Impl> impls;
};
struct Hold { std::string type; bool autoGap = true; double ms = 0; std::string source; };   // spareMs "auto" | ms
struct LossRow { std::string type, provider; int fromTier = 0, toTier = 0; std::string content; double loss = 0; std::string source, confidence; };
// a15/a16: Auto's provider order of a choice type (the user, 12-07: no hard-coded orders): rows tried in file order, the first whose
// "when" holds over the caller's facts wins; an entry is a provider with its own "when" and named whole-number fields
using When = std::map<std::string, std::vector<std::string>>;   // fact -> the values that match (yes / no: "true" / "false")
using Facts = std::map<std::string, std::string>;
// how far Auto goes on a levelled type while "when" holds: ceiling / floor = its levels, as a tier (0 = the top) or by a level's id (a "context" type's tiers
// count in the playing screen's list, so only an id names one of its levels for the plan). pins: it holds a value the user set too; note: the words the plan's notes give for it
struct Limit { std::string type; int ceiling = 0, floor = 0; When when{}; bool pins = false; std::string note{}, ceilingId{}, floorId{}; };
struct OrderEntry {
    std::string provider; When when; std::map<std::string, int> fields;
    int field(const std::string& k) const { auto f = fields.find(k); return f == fields.end() ? 0 : f->second; }
};
struct OrderRow { std::string type; When when; std::string note; std::vector<OrderEntry> order; };   // note: optional text Auto shows when the row decides
// f07: the rank of an engine's measured candidates (candidates.h), one row per candidate type ("ranks"): its classes tried in file order,
// the first whose "when" holds over a candidate's facts gives its rank (higher = better; equal = equal quality) and minK (the least
// multiplier it may run at); share: the part of a source interval the pick may take
struct RankClass { std::string id; When when; int rank = 0, minK = 0; };
struct RankRow { std::string type, note; double share = 0; std::vector<RankClass> classes; };
inline constexpr const char* kRankRows[] = { "fg.candidate", "upscale.anime" };   // read by candidates.h and anime_sr.h
// a name of "autoOn" / "autoOff": a setting field, or the type id of a hold without one; with a "when" it counts only while that holds
struct AutoName { std::string name; When when; };
struct End { int tier = -1; std::string provider; bool set() const { return tier >= 0 || !provider.empty(); } };
struct Segment {
    enum Kind { Step, Block, Auto } kind = Block;
    std::string type;                 // Step, Block (an id this binary does not know is kept and skipped)
    End from, to;                     // Step: one adjacent edge; Block: optional range (whole setting when unset)
    std::vector<Segment> members;     // Auto: Block or Step members
};
// a named number Auto's rules read (K5): types.json declares each once with its label, tip, unit, range and basis (confidence measured | seed: a
// guess no measurement backs yet); a preset's own row is its name and value
struct Number { std::string name; double value = 0; std::string confidence, source, label, tip, unit; double min = 0, max = 0; bool whole = false; };
// the numbers the code reads, each declared by types.json (a missing one is refused: the code keeps no copy to fall back to): the share of a source
// frame interval a plan may take (every route), the player's own GPU work per shown 4K frame, the height above which the CPU engine stops at x2, the bitrates
// (BitrateFact, BitsPerPixel) of the deband and the HDR boost, RTX Video HDR's peak at boost Low / Medium / High,
// what makes a film late inside it and what lets it go back up (step/window.h Shares)
enum class Num { Share, ShowMs4k, CpuMaxHeight, LowBitrate, HighBitrate, DebandAnimeLow, RtxHdrPeakLow, RtxHdrPeakMedium, RtxHdrPeakHigh, Late, LateBack, Lost, LostSevere, Others };
inline constexpr const char* kNumbers[] = { "share", "showMs4k", "cpuMaxHeight", "lowBitrate", "highBitrate", "debandAnimeLow", "rtxHdrPeakLow", "rtxHdrPeakMedium", "rtxHdrPeakHigh", "late", "lateBack", "lost", "lostSevere", "others" };   // by Num
// F30-1: what a preset file may leave out. A user preset stands on the preset its basedOn names (policy_set.h Build), every chain ends on
// the shipped defaults (types.json). Own first, then shipped: a question goes to the first of them that answers it (Owner, THE merge), so a
// file keeps only what it names. No merged list is built: an unnamed provider follows the named ones, an unnamed start setting keeps its place
struct Layer {
    std::vector<AutoName> autoOn, autoOff;      // what Auto means, On / Off, where the core has no gate of its own (settings.h AutoSwitch); in both: Off
    std::vector<Segment> start;
    std::vector<OrderRow> orders;               // Auto's provider order of a choice type (order())
    std::vector<RankRow> ranks;                 // the rank row of a candidate type (rankRow())
    std::vector<Limit> limits;                  // how far Auto goes (held()); one question = a type under a "when"
    std::vector<Number> numbers;                // NumberOf
    std::vector<Hold> holds;                    // ladder.h HoldSpareMs
    std::shared_ptr<const Layer> base;          // what it stands on (null: the shipped defaults themselves)
};
template <class Names> const Layer* Owner(const Layer& own, Names names) { const Layer* l = &own; while (l && !names(*l)) l = l->base.get(); return l; }
inline bool meets(const When& w, const Facts& f) {
    for (auto& [k, vs] : w) { auto x = f.find(k); if (x == f.end() || std::find(vs.begin(), vs.end(), x->second) == vs.end()) return false; }
    return true;
}
// a file that names `field`, under any "when", answers for it: no entry of it that holds = Off
inline bool AutoOn(const Layer& p, const std::string& field, const Facts& f = {}) {
    const auto in = [&](const std::vector<AutoName>& v, bool holds) { return std::any_of(v.begin(), v.end(), [&](const AutoName& n) { return n.name == field && (!holds || meets(n.when, f)); }); };
    const Layer* l = Owner(p, [&](const Layer& x) { return in(x.autoOn, false) || in(x.autoOff, false); });
    return l && in(l->autoOn, true) && !in(l->autoOff, true);
}
inline double NumberOf(const Layer& p, Num n) {
    const auto in = [&](const Layer& x) -> const Number* { for (const Number& v : x.numbers) if (v.name == kNumbers[size_t(n)]) return &v; return nullptr; };
    const Layer* l = Owner(p, in); return l ? in(*l)->value : 0;
}
// what a plan may take of a source picture's time, ms: the one place of that rule. fps: the film's, above 0
inline double BudgetMs(const Layer& p, double fps) { return 1000.0 / fps * NumberOf(p, Num::Share); }
// a fact of a "when" with the words for its values (a page's sentences are made of them; "" = goes without saying: the method can run)
struct Fact { std::string name; std::vector<std::pair<std::string, std::string>> words; };
// what "autoOn" / "autoOff" may name, with its words; facts: the ones a page offers for its "when" (none: it is read where nothing about the video is
// known, to_core.h, so a "when" on it is refused)
struct Switch { std::string name, label, tip; std::vector<std::string> facts; };
// what Auto means by a switch where no video is known: on / off, nothing = it depends on the video
inline std::optional<bool> AutoSays(const Layer& p, const std::string& field) {
    const auto rows = [&](const Layer& x) { std::vector<const AutoName*> r; for (auto* v : { &x.autoOn, &x.autoOff }) for (const AutoName& n : *v) if (n.name == field) r.push_back(&n); return r; };
    const Layer* l = Owner(p, [&](const Layer& x) { return !rows(x).empty(); });
    if (l) for (const AutoName* n : rows(*l)) if (!n->when.empty()) return std::nullopt;
    return AutoOn(p, field);
}
struct Types : Layer {   // the Layer: the shipped defaults
    int format = 0;
    int oldest = 0;                         // the oldest format a program may know and still read this file
    std::string defaultPolicy;   // defaultPolicy: the set's fallback id when neither a stored id nor its basedOn is loaded
    int defaultMenuOrder = 0;               // S25: the menu place of a policy file that sets no "menuOrder" (data: user presets after the built-ins)
    std::vector<Fact> facts;
    std::vector<Switch> switches;
    std::vector<Type> types;
    std::vector<LossRow> loss;
    const Type* find(const std::string& id) const {
        for (auto& t : types) if (t.id == id) return &t;
        return nullptr;
    }
    // the provider an engine part's method works for: its own id, or the one that names it in "methods"; empty: Auto knows neither
    std::string providerOf(const std::string& method) const {
        for (auto& t : types) for (auto& i : t.impls) if (i.provider == method || std::find(i.methods.begin(), i.methods.end(), method) != i.methods.end()) return i.provider;
        return {};
    }
    const Switch* switchOf(const std::string& name) const { for (auto& s : switches) if (s.name == name) return &s; return nullptr; }
};

struct Policy : Layer {   // the Layer: what its file names
    int format = 0;
    std::string id, name, basedOn;
    bool readOnly = false, avoidVisible = true, listed = true;   // listed: offered in the preset menus (optional; false = internal)
    std::optional<int> menuOrder;     // its place in the preset menus (optional; unset = types' defaultMenuOrder; ties by name)
    std::vector<std::string> knownTypes;
    std::vector<Segment> down, up;
    bool upMirror = true;
};
using Declared = std::map<std::string, std::set<std::string>>;   // adapter: "<type>/<provider>" -> native ids it can apply

// ------------------------------------------------------------------ strict reading (the shared parser is lenient)
namespace detail {
inline bool fail(std::string& err, const std::string& m) { if (err.empty()) err = m; return false; }
// Strict token scan before the lenient shared parser (it reads "1.2.3" as 1.2, "+1", ".5" or a bare "e"): outside strings
// only whitespace, { } [ ] : , the words true / false / null and a JSON number.
inline bool strictTokens(const std::string& t, std::string& err) {
    for (size_t i = 0; i < t.size();) {
        const char c = t[i];
        if (c == '"') { for (++i; i < t.size() && t[i] != '"'; ++i) if (t[i] == '\\') ++i; ++i; continue; }
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '{' || c == '}' || c == '[' || c == ']' || c == ':' || c == ',') { ++i; continue; }
        bool word = false;
        for (const char* w : {"true", "false", "null"}) {
            const size_t n = std::char_traits<char>::length(w);
            if (t.compare(i, n, w) == 0 && (i + n == t.size() || !std::isalnum((unsigned char)t[i + n]))) { i += n; word = true; break; }
        }
        if (word) continue;
        if (c != '-' && !(c >= '0' && c <= '9')) return fail(err, "bad token at " + std::to_string(i));
        size_t s = i, j = i;
        if (t[j] == '-') ++j;
        if (j < t.size() && t[j] == '0') ++j;
        else if (j < t.size() && t[j] >= '1' && t[j] <= '9') while (j < t.size() && t[j] >= '0' && t[j] <= '9') ++j;
        else return fail(err, "bad number at " + std::to_string(s));
        if (j < t.size() && t[j] == '.') { size_t d = ++j; while (j < t.size() && t[j] >= '0' && t[j] <= '9') ++j; if (j == d) return fail(err, "bad number at " + std::to_string(s)); }
        if (j < t.size() && (t[j] == 'e' || t[j] == 'E')) {
            ++j; if (j < t.size() && (t[j] == '+' || t[j] == '-')) ++j;
            size_t d = j; while (j < t.size() && t[j] >= '0' && t[j] <= '9') ++j;
            if (j == d) return fail(err, "bad number at " + std::to_string(s));
        }
        while (i < j) ++i;
        if (i < t.size() && (t[i] == '.' || t[i] == '-' || t[i] == '+' || t[i] == 'e' || t[i] == 'E' || (t[i] >= '0' && t[i] <= '9')))
            return fail(err, "bad number at " + std::to_string(s));
    }
    return true;
}
inline bool noDupKeys(const JValue& v, std::string& err) {
    if (v.type == JValue::Object) {
        std::set<std::string> k;
        for (auto& kv : v.o) { if (!k.insert(kv.first).second) return fail(err, "duplicate key \"" + kv.first + "\""); if (!noDupKeys(kv.second, err)) return false; }
    }
    if (v.type == JValue::Array) for (auto& e : v.a) if (!noDupKeys(e, err)) return false;
    return true;
}
inline bool readJson(const std::string& text, JValue& v, std::string& err) {
    std::string e;
    if (!strictTokens(text, err)) return false;
    if (!JsonParse(text, v, e)) return fail(err, "syntax: " + e);
    return noDupKeys(v, err) && (v.type == JValue::Object || fail(err, "top level is not an object"));
}
// field access: every key of an object must be in `allowed`; missing required = error. S21 (user card 12-14 01:2x): the reason is a
// plain sentence that keeps the fact (which value, what it must be); a top-level value (where "") names no place, a nested one adds it
inline std::string Value(const std::string& where, const std::string& k, const char* what = "value") { return std::string("The ") + what + " '" + k + "'" + (where.empty() ? "" : " (in " + where + ")"); }
inline std::string NotHeld(const std::string& where, const std::string& k, const char* what = "value") { return Value(where, k, what) + " is not one this file can hold"; }
inline bool onlyKeys(const JValue& o, std::initializer_list<const char*> allowed, const std::string& where, std::string& err) {
    if (o.type != JValue::Object) return fail(err, where + ": object expected");
    for (auto& kv : o.o) if (std::none_of(allowed.begin(), allowed.end(), [&](const char* a) { return kv.first == a; }))
        return fail(err, NotHeld(where, kv.first));
    return true;
}
inline bool getStr(const JValue& o, const char* k, std::string& out, const std::string& where, std::string& err, bool required = true) {
    const JValue* v = o.get(k);
    if (!v) return !required || fail(err, Value(where, k) + " is missing");
    if (v->type != JValue::String || v->s.empty()) return fail(err, Value(where, k) + " must be text, not empty");
    out = v->s; return true;
}
// S32: one id rule for a hand-made and a saved policy file, so any accepted id names its file (IdFile: folded, as SameId compares)
inline constexpr size_t kIdMax = 64;   // a file name every OS takes, with room for the folder
inline std::string IdFile(std::string id) { for (char& c : id) c = char(std::tolower((unsigned char)c)); return id; }
// S33: nor a name Windows keeps for a device, on every OS (a file made on one OS loads on all)
inline bool deviceName(const std::string& f) {
    return f == "con" || f == "prn" || f == "aux" || f == "nul" || (f.size() == 4 && (f.rfind("com", 0) == 0 || f.rfind("lpt", 0) == 0) && f.back() >= '1' && f.back() <= '9');
}
inline bool idOk(const std::string& id, std::string& err) {
    const std::string f = IdFile(id);
    return ((f.size() <= kIdMax && std::all_of(f.begin(), f.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'; }))
        || fail(err, Value("", "id") + " must be at most " + std::to_string(kIdMax) + " letters, digits or '-'"))
        && (!deviceName(f) || fail(err, Value("", "id") + " must not be a name Windows keeps for a device (con, prn, aux, nul, com1-9, lpt1-9)"));
}
inline bool isInt(const JValue& v) { return v.type == JValue::Number && v.n >= 0 && v.n <= 1e6 && v.n == std::floor(v.n); }
inline bool getInt(const JValue& o, const char* k, int& out, const std::string& where, std::string& err) {
    const JValue* v = o.get(k);
    if (!v || !isInt(*v)) return fail(err, Value(where, k) + " must be a whole number (0 or more)");
    out = int(v->n); return true;
}
inline bool getBool(const JValue& o, const char* k, bool& out, const std::string& where, std::string& err) {
    const JValue* v = o.get(k);
    if (!v || v->type != JValue::Bool) return fail(err, Value(where, k) + " must be true or false");
    out = v->b; return true;
}
inline bool getStrList(const JValue& o, const char* k, std::vector<std::string>& out, const std::string& where, std::string& err) {
    const JValue* v = o.get(k);
    if (!v || v->type != JValue::Array) return fail(err, Value(where, k) + " must be a list");
    for (auto& e : v->a) { if (e.type != JValue::String || e.s.empty()) return fail(err, Value(where, k, "list") + " holds something that is not text"); out.push_back(e.s); }
    return true;
}
inline bool getHold(const JValue& h, Hold& out, bool needSource, const std::string& where, std::string& err) {
    if (!onlyKeys(h, {"type", "spareMs", "source"}, where, err) || !getStr(h, "type", out.type, where, err)
        || !getStr(h, "source", out.source, where, err, needSource)) return false;
    const JValue* s = h.get("spareMs");
    if (s && s->type == JValue::String && s->s == "auto") { out.autoGap = true; return true; }
    if (s && s->type == JValue::Number && s->n >= 0 && std::isfinite(s->n)) { out.autoGap = false; out.ms = s->n; return true; }
    return fail(err, Value(where, "spareMs") + " must be \"auto\" or a number (0 or more)");
}
// holds are one row per type: a second row for a type already listed is an error
template <class Row> bool onePerType(const std::vector<Row>& rows, const Row& r, const std::string& where, std::string& err) {
    for (auto& o : rows) if (o.type == r.type) return fail(err, where + " " + r.type + ": listed twice");
    return true;
}
inline std::string num(double n);
// the "numbers" rows (optional in a preset's file): types.json declares them (declared null), a preset's row moves the value of a declared one inside its range
inline bool getNumbers(const JValue& r, const std::vector<Number>* declared, std::vector<Number>& out, std::string& err) {
    const JValue* v = r.get("numbers");
    if (!v && declared) return true;
    if (!v || v->type != JValue::Array) return fail(err, Value("", "numbers") + " must be a list");
    for (auto& nv : v->a) {
        Number N; const auto real = [&](const char* k, double& x) { const JValue* j = nv.get(k); if (j && j->type == JValue::Number && std::isfinite(j->n)) { x = j->n; return true; } return fail(err, Value("numbers", N.name, "number") + " needs a number as its '" + k + "'"); };
        if (!(declared ? onlyKeys(nv, {"name", "value", "confidence", "source"}, "numbers", err) : onlyKeys(nv, {"name", "label", "tip", "unit", "min", "max", "whole", "value", "confidence", "source"}, "numbers", err))
            || !getStr(nv, "name", N.name, "numbers", err) || !real("value", N.value) || !getStr(nv, "confidence", N.confidence, "numbers", err, !declared) || !getStr(nv, "source", N.source, "numbers", err, !declared)) return false;
        const Number* d = &N;
        if (declared) { d = nullptr; for (const Number& x : *declared) if (x.name == N.name) d = &x; if (!d) return fail(err, NotHeld("numbers", N.name, "number")); }
        else if (!getStr(nv, "label", N.label, "numbers", err) || !getStr(nv, "tip", N.tip, "numbers", err) || !getStr(nv, "unit", N.unit, "numbers", err) || !real("min", N.min) || !real("max", N.max)
            || (nv.get("whole") && !getBool(nv, "whole", N.whole, "numbers", err))) return false;
        for (const Number& x : out) if (x.name == N.name) return fail(err, Value("numbers", N.name, "number") + " is listed twice");
        if (N.value < d->min || N.value > d->max || (d->whole && N.value != std::floor(N.value))) return fail(err, Value("numbers", N.name, "number") + " must be " + (d->whole ? "a whole number, " : "") + num(d->min) + " to " + num(d->max) + " (" + d->unit + ")");
        if (!N.confidence.empty() && N.confidence != "measured" && N.confidence != "seed") return fail(err, Value("numbers", N.name, "number") + " must say measured or seed");
        out.push_back(std::move(N));
    }
    if (!declared) for (const char* n : kNumbers) if (std::none_of(out.begin(), out.end(), [&](const Number& x) { return x.name == n; })) return fail(err, Value("numbers", n, "number") + " is missing");
    return true;
}
// THE fit of a file and this program: their ranges of formats overlap (the interface auto-data; a preset names one format, the one it needs).
// A format goes up by one when the files gain something; "oldest" follows it when a program that does not know the gain cannot read them
// (a new key, since a file with an unknown key is refused whole; a changed meaning; something taken away)
inline bool fits(int oldest, int format, std::string& err) {
    if (oldest > format) return fail(err, Value("", "oldest") + " is above the format");
    return (oldest <= builtin::kFormat && format >= builtin::kFormatOldest) || fail(err, std::string("made for ") + (oldest > builtin::kFormat ? "a newer" : "an older") + " version of this program");
}
// a15/a16: "when" (optional): fact -> yes / no, a value, or a list of values
inline bool getWhen(const JValue& o, When& w, const std::string& where, std::string& err) {
    const JValue* v = o.get("when");
    if (!v) return true;
    if (v->type != JValue::Object || v->o.empty()) return fail(err, where + ": \"when\" must be an object of facts");
    for (auto& [k, x] : v->o) {
        std::vector<std::string>& vs = w[k];
        if (x.type == JValue::Bool) vs.push_back(x.b ? "true" : "false");
        else if (x.type == JValue::String && !x.s.empty()) vs.push_back(x.s);
        else if (x.type == JValue::Array && !x.a.empty()) { for (auto& s : x.a) if (s.type == JValue::String && !s.s.empty()) vs.push_back(s.s); else return fail(err, where + ": fact " + k + " lists a value that is not text"); }
        else return fail(err, where + ": fact " + k + " takes yes / no, a value or a list of values");
    }
    return true;
}
inline bool getAutoNames(const JValue& o, const char* k, const Types& T, std::vector<AutoName>& out, std::string& err) {
    const JValue* v = o.get(k);
    if (!v || v->type != JValue::Array) return fail(err, Value("", k) + " must be a list");
    for (auto& e : v->a) {
        AutoName n;
        if (e.type == JValue::String && !e.s.empty()) n.name = e.s;
        else if (e.type != JValue::Object) return fail(err, Value("", k, "list") + " holds something that is not text or a name with a \"when\"");
        else if (!onlyKeys(e, {"name", "when"}, k, err) || !getStr(e, "name", n.name, k, err) || !getWhen(e, n.when, std::string(k) + " " + n.name, err)) return false;
        for (auto& t : T.types) if (std::find(t.was.begin(), t.was.end(), n.name) != t.was.end()) n.name = t.id;
        if (const Switch* s = T.switchOf(n.name); s && s->facts.empty() && !n.when.empty()) return fail(err, Value(k, n.name, "switch") + " cannot have a \"when\": Auto sets it without knowing the video");
        out.push_back(std::move(n));
    }
    return true;
}
// types.json's "facts" and "switches" (the page's words; optional: a file without them has none)
inline bool getWords(const JValue& r, Types& out, std::string& err) {
    for (const char* k : { "facts", "switches" }) if (const JValue* v = r.get(k)) {
        if (v->type != JValue::Array) return fail(err, Value("", k) + " must be a list");
        for (auto& e : v->a) {
            if (*k == 'f') {
                Fact f; const JValue* w = nullptr;
                if (!onlyKeys(e, {"name", "words"}, k, err) || !getStr(e, "name", f.name, k, err)) return false;
                if (!(w = e.get("words")) || w->type != JValue::Object) return fail(err, Value(k, f.name, "fact") + " needs its words");
                for (auto& [x, s] : w->o) {   // "" = goes without saying, the page leaves it out
                    if (s.type != JValue::String) return fail(err, Value(f.name, x) + " must be text");
                    f.words.emplace_back(x, s.s);
                }
                out.facts.push_back(std::move(f)); continue;
            }
            Switch s;
            if (!onlyKeys(e, {"name", "label", "tip", "facts"}, k, err) || !getStr(e, "name", s.name, k, err) || !getStr(e, "label", s.label, k, err) || !getStr(e, "tip", s.tip, k, err)
                || (e.get("facts") && !getStrList(e, "facts", s.facts, k, err))) return false;
            for (auto& x : s.facts) if (std::none_of(out.facts.begin(), out.facts.end(), [&](const Fact& f) { return f.name == x; })) return fail(err, NotHeld("switch " + s.name, x, "fact"));
            out.switches.push_back(std::move(s));
        }
    }
    return true;
}
// the "orders" rows (optional in both files): a known type must be a choice type and each entry one of its providers; a type this
// build does not know is kept and skipped
inline bool getOrders(const JValue& r, const Types& T, std::vector<OrderRow>& out, std::string& err) {
    const JValue* v = r.get("orders");
    if (!v) return true;
    if (v->type != JValue::Array) return fail(err, Value("", "orders") + " must be a list");
    for (auto& rv : v->a) {
        OrderRow R; std::string w = "order #" + std::to_string(out.size());
        if (!onlyKeys(rv, {"type", "when", "note", "order"}, w, err) || !getStr(rv, "type", R.type, w, err) || !getWhen(rv, R.when, w, err)
            || (rv.get("note") && !getStr(rv, "note", R.note, w, err))) return false;
        w = "order " + R.type;
        const Type* t = T.find(R.type);
        if (t && t->kind != "choice") return fail(err, w + ": orders are for choice types");
        const JValue* ov = rv.get("order");
        if (!ov || ov->type != JValue::Array || ov->a.empty()) return fail(err, w + ": \"order\" must be a non-empty list");
        for (auto& ev : ov->a) {
            OrderEntry E;
            if (ev.type == JValue::String) E.provider = ev.s;
            else if (ev.type != JValue::Object || !getStr(ev, "provider", E.provider, w, err) || !getWhen(ev, E.when, w, err)) return fail(err, w + ": an entry is a provider id or an object with \"provider\"");
            else for (auto& [k, x] : ev.o) if (k != "provider" && k != "when") { if (!isInt(x)) return fail(err, w + " " + E.provider + ": " + k + " must be a whole number"); E.fields[k] = int(x.n); }
            if (t && std::none_of(t->impls.begin(), t->impls.end(), [&](const Impl& i) { return i.provider == E.provider; })) return fail(err, w + ": " + E.provider + " is not a provider of " + R.type);
            R.order.push_back(std::move(E));
        }
        out.push_back(std::move(R));
    }
    return true;
}
// the "limits" rows (types.json: optional), one per type and "when"
inline bool sameQuestion(const Limit& a, const Limit& b) { return a.type == b.type && a.when == b.when; }
inline bool getLimits(const JValue& r, const Types& T, std::vector<Limit>& out, std::string& err) {
    const JValue* ls = r.get("limits");
    if (!ls || ls->type != JValue::Array) return fail(err, Value("", "limits") + " must be a list");
    for (auto& lv : ls->a) {
        Limit L;
        if (!onlyKeys(lv, {"type", "when", "ceiling", "floor", "pins", "note"}, "limit", err) || !getStr(lv, "type", L.type, "limit", err)) return false;
        const std::string w = "limit " + L.type; const Type* t = T.find(L.type);
        if (t && t->kind != "ordinal") return fail(err, w + ": floors and ceilings are for levelled settings");
        const auto level = [&](const char* k, int& tier, std::string& id) {
            const JValue* v = lv.get(k);
            if (!v || v->type != JValue::String) return getInt(lv, k, tier, w, err);
            id = v->s; if (!t) return true;
            const std::vector<Level>& l = t->impls.front().levels;
            tier = int(std::find_if(l.begin(), l.end(), [&](const Level& x) { return x.id == id; }) - l.begin());
            return tier < int(l.size()) || fail(err, NotHeld(w, id, "level"));
        };
        if (!getWhen(lv, L.when, w, err) || !level("ceiling", L.ceiling, L.ceilingId) || !level("floor", L.floor, L.floorId)
            || (lv.get("pins") && !getBool(lv, "pins", L.pins, w, err)) || !getStr(lv, "note", L.note, w, err, false)) return false;
        if (L.ceiling > L.floor) return fail(err, w + ": floor above ceiling");
        if (t && !t->impls.front().contextLevels && L.floor >= int(t->impls.front().levels.size())) return fail(err, w + ": floor beyond its levels");
        for (auto& o : out) if (sameQuestion(o, L)) return fail(err, w + ": listed twice");
        out.push_back(std::move(L));
    }
    return true;
}
// the "ranks" rows (optional in both files): one per candidate type, its share, its classes (a class id, an optional "when", the rank,
// an optional minK)
inline bool getRanks(const JValue& r, std::vector<RankRow>& out, std::string& err) {
    const JValue* v = r.get("ranks");
    if (!v) return true;
    if (v->type != JValue::Array) return fail(err, Value("", "ranks") + " must be a list");
    for (auto& rv : v->a) {
        RankRow R; std::string w = "ranks #" + std::to_string(out.size());
        if (!onlyKeys(rv, {"type", "note", "share", "classes"}, w, err) || !getStr(rv, "type", R.type, w, err) || (rv.get("note") && !getStr(rv, "note", R.note, w, err))) return false;
        w = "ranks " + R.type;
        for (auto& o : out) if (o.type == R.type) return fail(err, w + ": listed twice");
        const JValue* s = rv.get("share");
        if (!s || s->type != JValue::Number || !(s->n > 0 && s->n <= 1)) return fail(err, w + ": \"share\" must be above 0 and at most 1");
        R.share = s->n;
        const JValue* cv = rv.get("classes");
        if (!cv || cv->type != JValue::Array || cv->a.empty()) return fail(err, w + ": \"classes\" must be a non-empty list");
        for (auto& c : cv->a) {
            RankClass C;
            if (!onlyKeys(c, {"class", "when", "rank", "minK"}, w, err) || !getStr(c, "class", C.id, w, err) || !getWhen(c, C.when, w + " " + C.id, err)
                || !getInt(c, "rank", C.rank, w + " " + C.id, err) || (c.get("minK") && !getInt(c, "minK", C.minK, w + " " + C.id, err))) return false;
            R.classes.push_back(std::move(C));
        }
        out.push_back(std::move(R));
    }
    return true;
}
// types.json names each rank row the code reads (a missing one is refused, as a missing number is)
inline bool hasRanks(const std::vector<RankRow>& rows, std::string& err) {
    for (const char* n : kRankRows) if (std::none_of(rows.begin(), rows.end(), [&](const RankRow& x) { return x.type == n; })) return fail(err, Value("ranks", n) + " is missing");
    return true;
}
}  // namespace detail

// ------------------------------------------------------------------ types.json
// declared: the platform adapter's native ids per type/provider
// (null = not checked); a provider the adapter does not declare is kept and skipped at resolve time.
inline bool parseTypesRaw(const std::string& bytes, const Declared* declared, Types& out, std::string& err) {
    using namespace detail;
    JValue r;
    if (!readJson(bytes, r, err) || !getInt(r, "format", out.format, "types", err) || !getInt(r, "oldest", out.oldest, "types", err) || !fits(out.oldest, out.format, err)   // first: a newer file may hold keys nobody here knows
        || !onlyKeys(r, {"format", "oldest", "defaultPolicy", "defaultMenuOrder", "autoOn", "facts", "switches", "types", "numbers", "holds", "limits", "loss", "orders", "ranks"}, "types", err)
        || !getStr(r, "defaultPolicy", out.defaultPolicy, "types", err) || !getInt(r, "defaultMenuOrder", out.defaultMenuOrder, "types", err)
        || !getWords(r, out, err) || !getAutoNames(r, "autoOn", out, out.autoOn, err)) return false;
    const JValue* ts = r.get("types");
    if (!ts || ts->type != JValue::Array) return fail(err, "types: \"types\" must be a list");
    for (auto& tv : ts->a) {
        Type t; std::string w = "type #" + std::to_string(out.types.size());
        if (!onlyKeys(tv, {"id", "kind", "onScreen", "reach", "requires", "label", "tip", "was", "impls"}, w, err) || !getStr(tv, "id", t.id, w, err)) return false;
        w = "type " + t.id;
        if (out.find(t.id)) return fail(err, w + ": listed twice");
        if (!getStr(tv, "kind", t.kind, w, err) || !getStr(tv, "onScreen", t.onScreen, w, err) || !getStr(tv, "reach", t.reach, w, err)
            || !getStrList(tv, "requires", t.needs, w, err) || !getStr(tv, "label", t.label, w, err) || !getStr(tv, "tip", t.tip, w, err)
            || (tv.get("was") && !getStrList(tv, "was", t.was, w, err))) return false;
        if (t.kind != "ordinal" && t.kind != "choice") return fail(err, w + ": kind must be ordinal or choice");
        if (t.onScreen != "none" && t.onScreen != "picture" && t.onScreen != "frameRate") return fail(err, w + ": onScreen must be none, picture or frameRate");
        if (t.reach != "live" && t.reach != "swap") return fail(err, w + ": reach must be live or swap");
        const JValue* is = tv.get("impls");
        if (!is || is->type != JValue::Array || is->a.empty()) return fail(err, w + ": \"impls\" must be a non-empty list");
        std::set<std::string> provs;
        for (auto& iv : is->a) {
            Impl im;
            if (!getStr(iv, "provider", im.provider, w, err)) return false;
            const std::string wi = w + " provider " + im.provider;
            if (!provs.insert(im.provider).second) return fail(err, wi + ": listed twice");
            std::vector<std::string> natives;
            if (t.kind == "choice") {
                if (!onlyKeys(iv, {"provider", "native", "label"}, wi, err) || !getStr(iv, "native", im.native, wi, err) || !getStr(iv, "label", im.label, wi, err, false)) return false;
                natives.push_back(im.native);
            } else {
                if (!onlyKeys(iv, {"provider", "methods", "context", "levels"}, wi, err) || (iv.get("methods") && !getStrList(iv, "methods", im.methods, wi, err)) || (iv.get("context") && !getBool(iv, "context", im.contextLevels, wi, err))) return false;
                const JValue* lv = iv.get("levels");   // context: the playing screen picks which of these levels it offers (tiers index its list)
                if (!lv || lv->type != JValue::Array || lv->a.size() < 2) return fail(err, wi + ": \"levels\" must be a list of 2 or more");
                else for (auto& l : lv->a) {
                    Level L;
                    if (!onlyKeys(l, {"id", "native"}, wi, err) || !getStr(l, "id", L.id, wi, err) || !getStr(l, "native", L.native, wi, err)) return false;
                    for (auto& o : im.levels) if (o.id == L.id) return fail(err, wi + ": level " + L.id + " listed twice");
                    natives.push_back(L.native); im.levels.push_back(L);
                }
            }
            if (declared) {
                auto d = declared->find(t.id + "/" + im.provider);
                if (d != declared->end())
                    for (auto& n : natives) if (!d->second.count(n)) return fail(err, wi + ": native \"" + n + "\" is not one the adapter declares");
            }
            t.impls.push_back(std::move(im));
        }
        out.types.push_back(std::move(t));
    }
    for (auto& t : out.types) for (auto& q : t.needs) if (!out.find(q) || q == t.id) return fail(err, "type " + t.id + ": requires unknown type " + q);
    const JValue* hs = r.get("holds");
    if (!hs || hs->type != JValue::Array) return fail(err, "types: \"holds\" must be a list");
    for (auto& hv : hs->a) {
        Hold h;
        if (!getHold(hv, h, true, "types hold", err)) return false;
        if (!out.find(h.type)) return fail(err, "types hold: unknown type " + h.type);
        if (!h.autoGap) return fail(err, "types hold " + h.type + ": shipped holds are \"auto\" (no shipped wait constants)");
        if (!onePerType(out.holds, h, "types hold", err)) return false;
        out.holds.push_back(h);
    }
    const JValue* ls = r.get("loss");
    if (!ls || ls->type != JValue::Array) return fail(err, "types: \"loss\" must be a list");
    for (auto& lv : ls->a) {
        LossRow L; const std::string w = "loss row #" + std::to_string(out.loss.size());
        if (!onlyKeys(lv, {"type", "provider", "fromTier", "toTier", "content", "loss", "source", "confidence"}, w, err)
            || !getStr(lv, "type", L.type, w, err) || !getStr(lv, "provider", L.provider, w, err) || !getInt(lv, "fromTier", L.fromTier, w, err)
            || !getInt(lv, "toTier", L.toTier, w, err) || !getStr(lv, "content", L.content, w, err) || !getStr(lv, "source", L.source, w, err)
            || !getStr(lv, "confidence", L.confidence, w, err)) return false;
        const JValue* x = lv.get("loss");
        if (!x || x->type != JValue::Number || !std::isfinite(x->n)) return fail(err, w + ": \"loss\" must be a number");
        L.loss = x->n;
        if (!out.find(L.type)) return fail(err, w + ": unknown type " + L.type);
        if (L.toTier != L.fromTier + 1) return fail(err, w + ": one edge (toTier = fromTier + 1)");
        if (L.confidence != "measured" && L.confidence != "interpolated" && L.confidence != "extrapolated")
            return fail(err, w + ": confidence must be measured, interpolated or extrapolated");
        out.loss.push_back(L);
    }
    return getNumbers(r, nullptr, out.numbers, err) && getOrders(r, out, out.orders, err) && getRanks(r, out.ranks, err) && hasRanks(out.ranks, err) && (!r.get("limits") || getLimits(r, out, out.limits, err));
}

// ------------------------------------------------------------------ policy files
namespace detail {
inline bool getEnd(const JValue& o, const char* k, End& e, const std::string& w, std::string& err) {
    const JValue* v = o.get(k);
    if (!v) return true;
    if (isInt(*v)) { e.tier = int(v->n); return true; }
    if (v->type == JValue::String && !v->s.empty()) { e.provider = v->s; return true; }
    return fail(err, w + ": \"" + k + "\" must be a tier (whole number) or a provider id");
}
inline bool getSegment(const JValue& sv, Segment& s, bool inAuto, const std::string& w, std::string& err) {
    if (inAuto && sv.type == JValue::String && !sv.s.empty()) { s.kind = Segment::Block; s.type = sv.s; return true; }
    if (sv.type != JValue::Object) return fail(err, w + ": segment must be an object");
    if (!inAuto && sv.get("auto")) {
        if (!onlyKeys(sv, {"auto"}, w, err)) return false;
        const JValue* m = sv.get("auto");
        if (m->type != JValue::Array || m->a.empty()) return fail(err, w + ": \"auto\" must be a non-empty list");
        s.kind = Segment::Auto;
        for (auto& mv : m->a) { Segment x; if (!getSegment(mv, x, true, w + " member", err)) return false; s.members.push_back(x); }
        return true;
    }
    const bool step = sv.get("step") != nullptr;
    s.kind = step ? Segment::Step : Segment::Block;
    if (!onlyKeys(sv, {step ? "step" : "block", "from", "to"}, w, err) || !getStr(sv, step ? "step" : "block", s.type, w, err)
        || !getEnd(sv, "from", s.from, w, err) || !getEnd(sv, "to", s.to, w, err)) return false;
    if (step && (!s.from.set() || !s.to.set())) return fail(err, w + ": a step needs \"from\" and \"to\"");
    if (s.from.set() != s.to.set()) return fail(err, w + ": \"from\" and \"to\" come together");
    return true;
}
// the tier interval [a, b) a segment covers on a known type (b = INT_MAX for an open block); false = not checkable (unknown
// provider id: kept and skipped)
inline bool span(const Segment& s, const Type& t, int& a, int& b, const std::string& w, std::string& err, bool& bad) {
    bad = false;
    auto pos = [&](const End& e, int& out) {
        if (t.kind == "choice") {
            if (e.tier >= 0) { bad = !fail(err, w + ": " + t.id + " takes provider ids"); return false; }
            for (size_t i = 0; i < t.impls.size(); ++i) if (t.impls[i].provider == e.provider) { out = int(i); return true; }
            return false;
        }
        if (!e.provider.empty()) { bad = !fail(err, w + ": " + t.id + " takes tiers"); return false; }
        size_t most = 0;   // tiers count per provider (C6); beyond every provider's levels is an error
        for (auto& i : t.impls) most = i.contextLevels ? size_t(1) << 30 : std::max(most, i.levels.size());
        if (size_t(e.tier) >= most) { bad = !fail(err, w + ": tier " + std::to_string(e.tier) + " beyond " + t.id + "'s levels"); return false; }
        out = e.tier; return true;
    };
    if (!s.from.set()) { a = 0; b = 1 << 30; return true; }
    if (!pos(s.from, a) || !pos(s.to, b)) return false;
    if (b <= a || (s.kind == Segment::Step && b != a + 1)) { bad = !fail(err, w + ": " + t.id + " edge must go one level down (from -> next)"); return false; }
    return true;
}
// one sequence: each edge at most once; a type's edges in its order (down: top first; start/up: deepest first);
// requires: down gives every dependent up before what it needs, start/up take what is needed first
inline bool checkSequence(const std::vector<Segment>& seq, bool down, const Types& T, const std::string& w, std::string& err) {
    struct Cover { int a, b; size_t seg; };
    std::map<std::string, std::vector<Cover>> cov;
    for (size_t i = 0; i < seq.size(); ++i) {
        const std::vector<Segment> one{seq[i]};
        for (auto& s : seq[i].kind == Segment::Auto ? seq[i].members : one) {
            const Type* t = T.find(s.type);
            if (!t) continue;   // unknown id: kept, skipped
            int a = 0, b = 0; bool bad = false;
            if (!span(s, *t, a, b, w, err, bad)) { if (bad) return false; continue; }
            for (auto& c : cov[s.type]) {
                if (a < c.b && c.a < b) return fail(err, w + ": " + s.type + " edge listed twice");
                if (c.seg != i && (down ? a < c.a : a > c.a)) return fail(err, w + ": " + s.type + " edges out of order");
            }
            cov[s.type].push_back({a, b, i});
        }
    }
    for (auto& [id, cs] : cov) {
        const Type* t = T.find(id);
        for (auto& q : t->needs) {
            auto r = cov.find(q);
            if (r == cov.end()) continue;
            for (auto& c : cs) for (auto& rc : r->second) {
                if (c.seg == rc.seg) continue;   // inside one Auto stretch: the evaluator keeps the order
                if (down ? c.seg > rc.seg : c.seg < rc.seg)
                    return fail(err, w + ": " + id + " needs " + q + (down ? " (give it up before " : " (take ") + q + (down ? ")" : " first)"));
            }
        }
    }
    return true;
}
inline bool getSequence(const JValue& r, const char* k, std::vector<Segment>& out, std::string& err) {
    const JValue* v = r.get(k);
    if (!v || v->type != JValue::Array) return fail(err, Value("", k) + " must be a list");
    for (auto& sv : v->a) { Segment s; if (!getSegment(sv, s, false, std::string(k) + " #" + std::to_string(out.size()), err)) return false; out.push_back(s); }
    return true;
}
}  // namespace detail

inline bool parsePolicyRaw(const std::string& bytes, const Types& T, Policy& out, std::string& err) {
    using namespace detail;
    JValue r;
    if (!readJson(bytes, r, err) || !getInt(r, "format", out.format, "", err)) return false;
    if (!fits(out.format, out.format, err)) { std::string skip; getStr(r, "name", out.name, "", skip); getStr(r, "basedOn", out.basedOn, "", skip); return false; }   // what it falls back to (policy_set.h At)
    if (!onlyKeys(r, {"format", "id", "name", "basedOn", "readOnly", "avoidVisible", "listed", "menuOrder", "knownTypes", "start", "down", "up", "limits", "holds", "numbers", "orders", "ranks", "autoOn", "autoOff"}, "", err)
        || (r.get("autoOn") && !getAutoNames(r, "autoOn", T, out.autoOn, err))
        || (r.get("autoOff") && !getAutoNames(r, "autoOff", T, out.autoOff, err))) return false;
    out.base = std::make_shared<const Layer>(T);   // a set links a user preset to the one it is based on
    if (!getStr(r, "id", out.id, "", err) || !getStr(r, "name", out.name, "", err) || !getStr(r, "basedOn", out.basedOn, "", err) || !idOk(out.id, err)
        || !getBool(r, "readOnly", out.readOnly, "", err) || !getBool(r, "avoidVisible", out.avoidVisible, "", err)
        || (r.get("listed") && !getBool(r, "listed", out.listed, "", err))
        || (r.get("menuOrder") && !getInt(r, "menuOrder", out.menuOrder.emplace(), "", err)) || !getStrList(r, "knownTypes", out.knownTypes, "", err) || !getSequence(r, "start", out.start, err)
        || !getSequence(r, "down", out.down, err)) return false;
    if (std::set<std::string>(out.knownTypes.begin(), out.knownTypes.end()).size() != out.knownTypes.size()) return fail(err, "policy: knownTypes lists a type twice");
    const JValue* up = r.get("up");
    if (up && up->type == JValue::String && up->s == "mirror") out.upMirror = true;
    else if (up && up->type == JValue::Array) { out.upMirror = false; if (!getSequence(r, "up", out.up, err)) return false; }
    else return fail(err, "policy: \"up\" must be \"mirror\" or a list");
    if (!checkSequence(out.start, false, T, "start", err) || !checkSequence(out.down, true, T, "down", err)
        || (!out.upMirror && !checkSequence(out.up, false, T, "up", err))) return false;
    if (!getLimits(r, T, out.limits, err)) return false;
    const JValue* hs = r.get("holds");
    if (!hs || hs->type != JValue::Array) return fail(err, Value("", "holds") + " must be a list");
    for (auto& hv : hs->a) {
        Hold h;
        if (!getHold(hv, h, false, "policy hold", err)) return false;
        if (!h.autoGap && out.readOnly) return fail(err, "policy hold " + h.type + ": a built-in waits \"auto\" (a number only in a user copy)");
        if (!onePerType(out.holds, h, "policy hold", err)) return false;
        out.holds.push_back(h);
    }
    return getNumbers(r, &T.numbers, out.numbers, err) && getOrders(r, T, out.orders, err) && getRanks(r, out.ranks, err);
}

// the entry points: all or nothing (a failed parse leaves `out` empty and names the first error)
inline bool parseTypes(const std::string& bytes, const Declared* declared, Types& out, std::string& err) {
    Types t; err.clear();
    const bool ok = parseTypesRaw(bytes, declared, t, err);
    out = ok ? std::move(t) : Types{};
    return ok;
}
inline bool parsePolicy(const std::string& bytes, const Types& T, Policy& out, std::string& err) {
    Policy p; err.clear();
    const bool ok = parsePolicyRaw(bytes, T, p, err);
    out = ok ? std::move(p) : Policy{};
    return ok;
}

// ------------------------------------------------------------------ format: canonical text (LF; root keys one per line;
// lists of objects one item per line; everything deeper on one line). Built-ins are stored in this form.
namespace detail {
inline JValue S(const std::string& s) { JValue v; v.type = JValue::String; v.s = s; return v; }
inline JValue N(double n) { JValue v; v.type = JValue::Number; v.n = n; return v; }
inline JValue B(bool b) { JValue v; v.type = JValue::Bool; v.b = b; return v; }
inline JValue A() { JValue v; v.type = JValue::Array; return v; }
inline JValue O() { JValue v; v.type = JValue::Object; return v; }
inline void add(JValue& o, const char* k, JValue v) { o.o.emplace_back(k, std::move(v)); }
inline JValue strs(const std::vector<std::string>& l) { JValue a = A(); for (auto& s : l) a.a.push_back(S(s)); return a; }
// whole numbers below this print through %lld, exactly (far under 2^53, where a double still holds every whole number)
constexpr double kJsonWholeMax = 1e15;
inline std::string num(double n) {   // shortest text that reads back to the same double
    char b[40];
    if (n == std::floor(n) && std::fabs(n) < kJsonWholeMax) { std::snprintf(b, sizeof b, "%lld", (long long)n); return b; }
    for (int p = 1; p <= std::numeric_limits<double>::max_digits10; ++p) { std::snprintf(b, sizeof b, "%.*g", p, n); if (std::strtod(b, nullptr) == n) break; }
    return Pointed(b);
}
inline void compact(const JValue& v, std::string& o) {
    switch (v.type) {
        case JValue::Null: o += "null"; break;
        case JValue::Bool: o += v.b ? "true" : "false"; break;
        case JValue::Number: o += num(v.n); break;
        case JValue::String: o += '"' + JsonEscape(v.s) + '"'; break;
        case JValue::Array: o += '['; for (size_t i = 0; i < v.a.size(); ++i) { if (i) o += ", "; compact(v.a[i], o); } o += ']'; break;
        case JValue::Object:
            o += '{';
            for (size_t i = 0; i < v.o.size(); ++i) { if (i) o += ", "; o += '"' + JsonEscape(v.o[i].first) + "\": "; compact(v.o[i].second, o); }
            o += '}'; break;
    }
}
inline std::string document(const JValue& root) {
    std::string o = "{\n";
    for (size_t i = 0; i < root.o.size(); ++i) {
        const JValue& v = root.o[i].second;
        o += "  \"" + JsonEscape(root.o[i].first) + "\": ";
        if (v.type == JValue::Array && !v.a.empty() && v.a.front().type == JValue::Object) {
            o += "[\n";
            for (size_t j = 0; j < v.a.size(); ++j) { o += "    "; compact(v.a[j], o); o += j + 1 < v.a.size() ? ",\n" : "\n"; }
            o += "  ]";
        } else compact(v, o);
        o += i + 1 < root.o.size() ? ",\n" : "\n";
    }
    return o + "}\n";
}
inline JValue hold(const Hold& h) {
    JValue o = O(); add(o, "type", S(h.type)); add(o, "spareMs", h.autoGap ? S("auto") : N(h.ms));
    if (!h.source.empty()) add(o, "source", S(h.source));
    return o;
}
inline JValue end(const End& e) { return e.tier >= 0 ? N(e.tier) : S(e.provider); }
inline JValue segment(const Segment& s, bool inAuto) {
    if (s.kind == Segment::Auto) { JValue m = A(); for (auto& x : s.members) m.a.push_back(segment(x, true)); JValue o = O(); add(o, "auto", m); return o; }
    if (inAuto && s.kind == Segment::Block && !s.from.set()) return S(s.type);
    JValue o = O(); add(o, s.kind == Segment::Step ? "step" : "block", S(s.type));
    if (s.from.set()) { add(o, "from", end(s.from)); add(o, "to", end(s.to)); }
    return o;
}
inline JValue sequence(const std::vector<Segment>& l) { JValue a = A(); for (auto& s : l) a.a.push_back(segment(s, false)); return a; }
inline JValue when(const When& w) {
    JValue o = O();
    for (auto& [k, vs] : w) add(o, k.c_str(), vs.size() == 1 && (vs[0] == "true" || vs[0] == "false") ? B(vs[0] == "true") : vs.size() == 1 ? S(vs[0]) : strs(vs));
    return o;
}
inline JValue autoNames(const std::vector<AutoName>& l) { JValue a = A(); for (auto& n : l) { if (n.when.empty()) { a.a.push_back(S(n.name)); continue; } JValue o = O(); add(o, "name", S(n.name)); add(o, "when", when(n.when)); a.a.push_back(o); } return a; }
inline JValue orders(const std::vector<OrderRow>& rows) {
    JValue a = A();
    for (auto& R : rows) {
        JValue o = O(), l = A(); add(o, "type", S(R.type)); if (!R.when.empty()) add(o, "when", when(R.when)); if (!R.note.empty()) add(o, "note", S(R.note));
        for (auto& E : R.order) {
            if (E.when.empty() && E.fields.empty()) { l.a.push_back(S(E.provider)); continue; }
            JValue e = O(); add(e, "provider", S(E.provider)); if (!E.when.empty()) add(e, "when", when(E.when));
            for (auto& [k, n] : E.fields) add(e, k.c_str(), N(n));
            l.a.push_back(e);
        }
        add(o, "order", l); a.a.push_back(o);
    }
    return a;
}
inline JValue limits(const std::vector<Limit>& rows) {
    JValue a = A();
    const auto level = [](int tier, const std::string& id) { return id.empty() ? N(tier) : S(id); };
    for (auto& L : rows) {
        JValue o = O(); add(o, "type", S(L.type)); if (!L.when.empty()) add(o, "when", when(L.when)); add(o, "ceiling", level(L.ceiling, L.ceilingId)); add(o, "floor", level(L.floor, L.floorId));
        if (L.pins) add(o, "pins", B(true)); if (!L.note.empty()) add(o, "note", S(L.note));
        a.a.push_back(o);
    }
    return a;
}
inline JValue numbers(const std::vector<Number>& rows) {
    JValue a = A();
    for (auto& n : rows) {
        JValue o = O(); add(o, "name", S(n.name));
        if (!n.label.empty()) { add(o, "label", S(n.label)); add(o, "tip", S(n.tip)); add(o, "unit", S(n.unit)); add(o, "min", N(n.min)); add(o, "max", N(n.max)); if (n.whole) add(o, "whole", B(true)); }
        add(o, "value", N(n.value)); if (!n.confidence.empty()) add(o, "confidence", S(n.confidence)); if (!n.source.empty()) add(o, "source", S(n.source));
        a.a.push_back(o);
    }
    return a;
}
inline JValue ranks(const std::vector<RankRow>& rows) {
    JValue a = A();
    for (auto& R : rows) {
        JValue o = O(), l = A(); add(o, "type", S(R.type)); if (!R.note.empty()) add(o, "note", S(R.note)); add(o, "share", N(R.share));
        for (auto& C : R.classes) {
            JValue c = O(); add(c, "class", S(C.id)); if (!C.when.empty()) add(c, "when", when(C.when)); add(c, "rank", N(C.rank)); if (C.minK) add(c, "minK", N(C.minK));
            l.a.push_back(c);
        }
        add(o, "classes", l); a.a.push_back(o);
    }
    return a;
}
}  // namespace detail

inline std::string format(const Types& t) {
    using namespace detail;
    JValue r = O(), ts = A(), hs = A(), ls = A();
    add(r, "format", N(t.format)); add(r, "oldest", N(t.oldest)); add(r, "defaultPolicy", S(t.defaultPolicy)); add(r, "defaultMenuOrder", N(t.defaultMenuOrder)); add(r, "autoOn", autoNames(t.autoOn));
    JValue fs = A(), ws = A();
    for (auto& f : t.facts) { JValue o = O(), w = O(); add(o, "name", S(f.name)); for (auto& [k, s] : f.words) add(w, k.c_str(), S(s)); add(o, "words", w); fs.a.push_back(o); }
    for (auto& s : t.switches) { JValue o = O(); add(o, "name", S(s.name)); add(o, "label", S(s.label)); add(o, "tip", S(s.tip)); if (!s.facts.empty()) add(o, "facts", strs(s.facts)); ws.a.push_back(o); }
    if (!t.facts.empty()) add(r, "facts", fs); if (!t.switches.empty()) add(r, "switches", ws);
    for (auto& x : t.types) {
        JValue o = O(), is = A();
        add(o, "id", S(x.id)); add(o, "kind", S(x.kind)); add(o, "onScreen", S(x.onScreen)); add(o, "reach", S(x.reach));
        add(o, "requires", strs(x.needs)); add(o, "label", S(x.label)); add(o, "tip", S(x.tip)); if (!x.was.empty()) add(o, "was", strs(x.was));
        for (auto& im : x.impls) {
            JValue i = O(); add(i, "provider", S(im.provider));
            if (x.kind == "choice") { add(i, "native", S(im.native)); if (!im.label.empty()) add(i, "label", S(im.label)); }
            else { if (!im.methods.empty()) add(i, "methods", strs(im.methods)); if (im.contextLevels) add(i, "context", B(true));
                JValue lv = A(); for (auto& L : im.levels) { JValue l = O(); add(l, "id", S(L.id)); add(l, "native", S(L.native)); lv.a.push_back(l); } add(i, "levels", lv); }
            is.a.push_back(i);
        }
        add(o, "impls", is); ts.a.push_back(o);
    }
    for (auto& h : t.holds) hs.a.push_back(hold(h));
    for (auto& L : t.loss) {
        JValue o = O(); add(o, "type", S(L.type)); add(o, "provider", S(L.provider)); add(o, "fromTier", N(L.fromTier)); add(o, "toTier", N(L.toTier));
        add(o, "content", S(L.content)); add(o, "loss", N(L.loss)); add(o, "source", S(L.source)); add(o, "confidence", S(L.confidence));
        ls.a.push_back(o);
    }
    add(r, "types", ts); add(r, "numbers", numbers(t.numbers)); add(r, "holds", hs); if (!t.limits.empty()) add(r, "limits", limits(t.limits)); add(r, "loss", ls); add(r, "orders", orders(t.orders)); if (!t.ranks.empty()) add(r, "ranks", ranks(t.ranks));
    return document(r);
}
inline std::string format(const Policy& p) {
    using namespace detail;
    JValue r = O(), hs = A();
    add(r, "format", N(p.format)); add(r, "id", S(p.id)); add(r, "name", S(p.name)); add(r, "basedOn", S(p.basedOn));
    add(r, "readOnly", B(p.readOnly)); add(r, "avoidVisible", B(p.avoidVisible)); if (!p.listed) add(r, "listed", B(false)); if (p.menuOrder) add(r, "menuOrder", N(*p.menuOrder)); add(r, "knownTypes", strs(p.knownTypes));
    add(r, "start", sequence(p.start)); add(r, "down", sequence(p.down)); add(r, "up", p.upMirror ? S("mirror") : sequence(p.up));
    for (auto& h : p.holds) hs.a.push_back(hold(h));
    add(r, "limits", limits(p.limits)); add(r, "holds", hs);
    if (!p.numbers.empty()) add(r, "numbers", numbers(p.numbers));
    if (!p.orders.empty()) add(r, "orders", orders(p.orders));
    if (!p.ranks.empty()) add(r, "ranks", ranks(p.ranks));
    if (!p.autoOn.empty()) add(r, "autoOn", autoNames(p.autoOn)); if (!p.autoOff.empty()) add(r, "autoOff", autoNames(p.autoOff));
    return document(r);
}

// ------------------------------------------------------------------ the evaluator (a15e, spec notes-p4 A): which edge Auto takes
// next. Pure: the state, the policy's limits and a cost question come in, (edge, why) goes out. Nothing in the product calls it
// yet (a15 / a16 route the ladder and the fill through it). Choice types (providers) are not stepped: no built-in lists one.
struct Edge { std::string type; int from = -1, to = -1; bool set() const { return !type.empty(); } };   // one adjacent tier move
struct Answer { Edge edge; std::string why; };
// tier per type (missing = 0 = top); levels: a "context" type's count; facts: the caller's limits now (pins = the user's non-Auto
// values, no path to apply a type now, the ladder's taken ceilings), read with the policy's limits, tightest wins (a15d)
struct State { std::map<std::string, int> tier, levels; std::vector<Limit> facts; };
using Effective = std::function<costs::Estimate(const Edge&)>;   // the edge's ms: a down edge saves it, an up edge costs it (MEAS)

namespace detail {
inline int tierOf(const State& s, const std::string& id) { auto f = s.tier.find(id); return f == s.tier.end() ? 0 : f->second; }
inline std::string levelId(const Type& t, int tier) {
    const Impl& i = t.impls.front();
    return !i.contextLevels && tier >= 0 && tier < int(i.levels.size()) ? i.levels[size_t(tier)].id : std::to_string(tier);   // a context tier: the screen's list
}
// the ONE walker: per segment of `seq` (Auto members in file order; reversed = the down list read upward, the mirror) the
// adjacent move from the current tier inside the segment's span, the policy's limits (the ones that always hold: the walk knows no facts of a "when") and the state's facts (a pin: ceiling == floor)
inline std::vector<Edge> candidates(const Types& T, const Policy& P, const std::vector<Segment>& seq, const State& s, bool down, bool reversed) {
    std::vector<Segment> flat;
    for (auto& g : seq) if (g.kind == Segment::Auto) flat.insert(flat.end(), g.members.begin(), g.members.end()); else flat.push_back(g);
    if (reversed) std::reverse(flat.begin(), flat.end());
    std::vector<Edge> out;
    for (auto& g : flat) {
        const Type* t = T.find(g.type);
        if (!t || t->kind != "ordinal") continue;   // an unknown id is kept and skipped; choice types are not stepped here
        int a = 0, b = 0; bool bad = false; std::string e;
        if (!span(g, *t, a, b, "", e, bad)) continue;
        const Impl& im = t->impls.front();
        int lo = 0, hi = (im.contextLevels ? (s.levels.count(t->id) ? s.levels.at(t->id) : 0) : int(im.levels.size())) - 1;
        for (auto* ls : { &P.limits, &s.facts }) for (auto& L : *ls) if (L.type == t->id && L.when.empty()) {   // a "context" type's level named by its id stands in the full list, not in the state's: the plan holds it (held)
            if (!im.contextLevels || L.ceilingId.empty()) lo = std::max(lo, L.ceiling);
            if (!im.contextLevels || L.floorId.empty()) hi = std::min(hi, L.floor);
        }
        const int c = tierOf(s, t->id), to = down ? c + 1 : c - 1;
        if (to >= lo && to <= hi && std::min(c, to) >= a && std::max(c, to) <= b) out.push_back({ t->id, c, to });
    }
    return out;
}
// a down edge that saves nothing measured is passed through (its tier taken, the walk starts again: P809 0 -> 5), so the walk
// reaches every tier in list order; the answer's edge starts where the pass-through left its type
inline Answer next(const Types& T, const Policy& P, State s, const Effective& eff, bool down) {
    std::string skipped;
    for (bool passed = true; passed;) {
        passed = false;
        for (auto& e : candidates(T, P, down || P.upMirror ? P.down : P.up, s, down, !down && P.upMirror)) {
            const Type& t = *T.find(e.type);
            const costs::Estimate m = eff(e);
            if (down && m.confidence != costs::Confidence::None && !(m.ms > 0)) { skipped += "; " + t.label + " saves nothing measured"; s.tier[e.type] = e.to; passed = true; break; }
            return { e, t.label + ": " + levelId(t, e.from) + " -> " + levelId(t, e.to) + skipped };
        }
    }
    return { {}, std::string(down ? "nothing left to give up" : "nothing left to take back") + skipped };
}
}  // namespace detail

inline Answer nextDown(const Types& T, const Policy& P, const State& s, const Effective& eff) { return detail::next(T, P, s, eff, true); }
inline Answer nextUp(const Types& T, const Policy& P, const State& s, const Effective& eff) { return detail::next(T, P, s, eff, false); }
// from `s`, the start order's up edges (protected most first) while their known cost fits the budget, to a fixed point; an edge
// whose cost is not known is never taken (no guessed cost, Standard 6)
inline State fill(const Types& T, const Policy& P, State s, double budgetMs, const Effective& eff) {
    for (bool took = true; took;) {
        took = false;
        for (auto& e : detail::candidates(T, P, P.start, s, false, false)) {
            const costs::Estimate m = eff(e);
            if (m.confidence == costs::Confidence::None || !(m.ms <= budgetMs)) continue;
            budgetMs -= m.ms; s.tier[e.type] = e.to; took = true; break;
        }
    }
    return s;
}
// a15/a16: the order row of `type` under the caller's facts: a layer's first row whose "when" holds (a fact the caller does not give
// fails). order() (F8-2, every choice type): a provider's entries come from the first layer whose row names it (in any entry), own ones
// ahead, so a user order never drops a provider by omission. An entry whose own "when" fails is left out, and the provider it names is not
// taken from a later layer either: naming a provider under a "when" that fails here leaves it out (the one way a preset excludes one)
inline const OrderRow* firstRow(const std::vector<OrderRow>& rows, const std::string& type, const Facts& f) {
    for (auto& r : rows) if (r.type == type && meets(r.when, f)) return &r;
    return nullptr;
}
inline const OrderRow* row(const Layer& P, const std::string& type, const Facts& f) {
    const Layer* l = Owner(P, [&](const Layer& x) { return firstRow(x.orders, type, f) != nullptr; });
    return l ? firstRow(l->orders, type, f) : nullptr;
}
// the limit that holds `type` under the facts: the tier Auto goes to at most (0: none) and its row's note. The tightest row that holds wins; a layer's row stands in place of the
// same question's of a layer below it. pinned: the user's own value, which only a row with "pins" holds
struct Held { int tier = 0; std::string note; const Limit* row = nullptr; };
inline Held held(const Types& T, const Layer& P, const std::string& type, const Facts& f, bool pinned) {
    Held h; const Type* t = T.find(type); const bool screen = t && t->impls.front().contextLevels;
    for (const Layer* l = &P; l; l = l->base.get())
        for (const Limit& L : l->limits)
            if (L.type == type && L.ceiling > h.tier && (L.pins || !pinned) && !(screen && L.ceilingId.empty()) && meets(L.when, f)
                && Owner(P, [&](const Layer& x) { return std::any_of(x.limits.begin(), x.limits.end(), [&](const Limit& o) { return detail::sameQuestion(o, L); }); }) == l) h = { L.ceiling, L.note, &L };
    return h;
}
// what a type's tier stands for: its native word; as a number (LevelAt). kLowest: its last tier
inline constexpr int kLowest = -1;
inline const std::string& NativeAt(const Types& T, const std::string& type, int tier) {
    static const std::string none; const Type* t = T.find(type); const size_t n = t ? t->impls.front().levels.size() : 0, i = tier == kLowest ? n - 1 : size_t(tier);
    return i < n ? t->impls.front().levels[i].native : none;
}
inline int LevelAt(const Types& T, const std::string& type, int tier) { return std::atoi(NativeAt(T, type, tier).c_str()); }
// the rank row of a candidate type: the policy's own, else the one it stands on (none: nullptr)
inline const RankRow* rankRow(const Layer& P, const std::string& type) {
    const auto in = [&](const Layer& x) -> const RankRow* { for (const RankRow& r : x.ranks) if (r.type == type) return &r; return nullptr; };
    const Layer* l = Owner(P, in); return l ? in(*l) : nullptr;
}
inline std::vector<const OrderEntry*> order(const Layer& P, const std::string& type, const Facts& f) {
    std::vector<const OrderEntry*> out;
    const auto names = [&](const Layer& x, const std::string& p) { const OrderRow* r = firstRow(x.orders, type, f); return r && std::any_of(r->order.begin(), r->order.end(), [&](const OrderEntry& e) { return e.provider == p; }); };
    for (const Layer* l = &P; l; l = l->base.get())
        if (const OrderRow* r = firstRow(l->orders, type, f))
            for (auto& e : r->order) if (meets(e.when, f) && Owner(P, [&](const Layer& x) { return names(x, e.provider); }) == l) out.push_back(&e);
    return out;
}

}  // namespace pm::policy
