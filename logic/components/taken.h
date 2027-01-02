// logic/components/taken.h: the makers' versions this PC has taken beyond the signed list, and what the user decided about them. Pure: the one member
// `newest` of the install record (installed.h State), and the list's pin rows as they stand with it. The pipeline that fills it: newest.h.
//   Newest    off = back to the tested set: no version beyond the list's; keep = the parts whose version stays; looked = when the makers' pages were last read;
//             taken = pins.json's rows at such a version, in pins.json's shape with the hashes measured here (base = the list's version then); waiting = loaded and checked,
//             not in its place yet (kBegan: how many trials of it broke off; kListed: the list named it, and it waits as long as the list does); was = the rows of the package before its last change; found = what a user is told about a newer version (Told);
//             cut = on which evenings a clock ended the self-test of a version (cuts.h, which alone reads and writes it);
//             trial = while new files are tried: the records as they were, by part. They come back with the old files (operations.h Mark), whoever brings those back
//   Standing (operations.h, which sees what is here)  pins.json with the rows of what is here in it, where that is what counts: what Repair, the plan, a runtime being built and the page go by
#pragma once
#include "discover.h"
#include "components.h"

namespace pm { namespace components {
// state: one of kTold. ready = loaded and checked, it goes in when nothing holds the part (why: who does); click = out, not loaded (looked only, or it could not be
// loaded: why); waits = this PushMPC does not take it yet; beside = a part that is kept and this one run together (why); failed = it did not pass here and is not offered again for this core and driver; later = loaded, but its
// test gave no answer: the version that was here stays, the next check tries it again; unfinished = its test broke off kBroken times, or a clock ended it on kCutEvenings evenings: not offered again either, until a person asks
struct Told { std::string version, state, why; };
inline constexpr const char* kTold[] = { "ready", "click", "waits", "failed", "later", "unfinished", "beside" };
enum ToldState { kReady, kClick, kWaits, kDidNotPass, kLater, kUnfinished, kBeside };
using PinRows = std::map<std::string, JValue>;   // by pins.json's key: an id, or <id>@<arch>
struct Cut { std::string version; int evenings = 0; int64_t from = 0, last = 0; std::string day; };   // from, last: the first and the last cut of the last evening, seconds; day: the date it began on
struct Untested { std::string version, why; };   // it went in without a passed self-test, and why (cuts.h)
struct Newest {
    bool off = false; std::string looked; std::vector<std::string> keep; PinRows taken, waiting, was, trial; std::map<std::string, Told> found; std::map<std::string, Cut> cut; std::map<std::string, Untested> untested; Members rest;
    bool keeps(const std::string& id) const { return std::find(keep.begin(), keep.end(), id) != keep.end(); }
};
inline constexpr const char* kBegan = "began", * kListed = "listed";
inline std::string IdOf(const std::string& key) { return key.substr(0, key.find('@')); }

inline Newest NewestOf(const State& s) {
    using namespace record_text;
    const JValue& v = s.newest; Newest n; n.off = v.boolean("off"); n.looked = Str(v, "looked"); n.keep = Strs(v, "keep");
    const auto rows = [&](const char* key, PinRows& to) { if (const JValue* o = v.get(key)) for (const auto& [k, r] : o->o) to[k] = r; };
    rows("taken", n.taken); rows("waiting", n.waiting); rows("was", n.was); rows("trial", n.trial);
    if (const JValue* o = v.get("found")) for (const auto& [id, t] : o->o) n.found[id] = { Str(t, "version"), Str(t, "state"), Str(t, "why") };
    if (const JValue* o = v.get("cut")) for (const auto& [id, c] : o->o) { const auto whole = [&](const char* key) { const JValue* x = c.get(key); return x && x->type == JValue::Number ? int64_t(x->n) : int64_t(0); }; n.cut[id] = { Str(c, "version"), int(whole("evenings")), whole("from"), whole("last"), Str(c, "day") }; }
    if (const JValue* o = v.get("untested")) for (const auto& [id, u] : o->o) n.untested[id] = { Str(u, "version"), Str(u, "why") };
    n.rest = Rest(v, { { "cut", JValue::Object }, { "untested", JValue::Object }, { "off", JValue::Bool }, { "looked", JValue::String }, { "keep", JValue::Array }, { "taken", JValue::Object }, { "waiting", JValue::Object }, { "was", JValue::Object }, { "trial", JValue::Object }, { "found", JValue::Object } });
    return n;
}
inline void Put(State& s, const Newest& n) {
    record_text::Out o;
    const auto rows = [](const auto& m, const auto& one) { record_text::Out x; for (const auto& [k, r] : m) x.raw(k, one(r)); return x.end({}); };
    const auto pins = [&](const char* key, const PinRows& m) { if (!m.empty()) o.raw(key, rows(m, [](const JValue& r) { return JsonText(r); })); };
    if (n.off) o.raw("off", "true");
    o.text("looked", n.looked);
    if (!n.keep.empty()) o.raw("keep", record_text::List(n.keep, [](const std::string& id) { return "\"" + JsonEscape(id) + "\""; }));
    pins("taken", n.taken); pins("waiting", n.waiting); pins("was", n.was); pins("trial", n.trial);
    if (!n.found.empty()) o.raw("found", rows(n.found, [](const Told& t) { return record_text::Out().text("version", t.version).text("state", t.state).text("why", t.why).end({}); }));
    if (!n.cut.empty()) o.raw("cut", rows(n.cut, [](const Cut& c) { return record_text::Out().text("version", c.version).raw("evenings", std::to_string(c.evenings)).raw("from", std::to_string(c.from)).raw("last", std::to_string(c.last)).text("day", c.day).end({}); }));
    if (!n.untested.empty()) o.raw("untested", rows(n.untested, [](const Untested& u) { return record_text::Out().text("version", u.version).text("why", u.why).end({}); }));
    std::string err; JsonParse(o.end(n.rest), s.newest, err);
}

// ------------------------------------------------------------------ which versions the signed list lets in
// a maker's version inside "<op><version> ..." (>=, <=, >, <), all of them; "" = any
inline bool InRange(const std::string& accepts, const std::string& version) {
    std::istringstream in(accepts);
    for (std::string one; in >> one;) {
        const size_t at = one.find_first_not_of("<>="); if (at == one.npos) return false;
        const auto have = discover::OrderOf(version), edge = discover::OrderOf(one.substr(at));
        if (!(one[0] == '>' ? have > edge : have < edge) && !(one[1] == '=' && have == edge)) return false;
    }
    return true;
}
// why a download or a file with this SHA-256 is known to cause trouble; "" = it is not
inline std::string Blocked(const JValue& pins, const std::string& sha256) {
    if (const JValue* l = pins.get("blocked")) for (const JValue& b : l->a) if (!sha256.empty() && SameText(b.str("sha256"), sha256)) return b.str("why");
    return "";
}
inline std::string Blocked(const JValue& pins, const JValue& row) {
    std::string why = Blocked(pins, row.str("sha256"));
    if (const JValue* files = row.get("files")) for (const JValue& f : files->a) if (why.empty()) why = Blocked(pins, f.str("sha256"));
    return why;
}
inline bool SameRow(JValue a, JValue b) {   // whatever was written beside it
    for (JValue* r : { &a, &b }) std::erase_if(r->o, [](const auto& kv) { return kv.first == "base"; });
    return JsonText(a) == JsonText(b);
}
// the version its maker's page calls the row by: what its addresses say (a part in a larger package has a number of its own beside it), else the row's own
inline std::string SourceVersion(const JValue& pins, const std::string& id, const JValue& row) {
    if (const JValue* l = pins.get("upstream")) for (const JValue& e : l->a) if (const JValue* ids = e.get("rows")) for (const JValue& one : ids->a) if (one.s == id) if (const std::string v = discover::Have(e, row); !v.empty()) return v;
    return row.str("version");
}
} }  // namespace pm::components
