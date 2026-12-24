// logic/components/installed.h: what is installed, in one record that everyone reads: the updater (its one writer, components.h Save), the core, the
// filter, Setup and every player module. It answers "is this the file the record names", so a maker's newer file is taken without a new build of
// ours. Pure: std only; the caller gives the hash (platform/os/file_hash.h) and the root.
//   The file  <install root>/<kStateFile>: {"now", "oldest", "newest" (the makers' newer versions: taken.h), "records": {"<part>": Record}}. For ever after 1.0: now, oldest, records, and
//             a record is an object. Versions are a range: we read a file whose `oldest` is not above kRecordNow; a newer one reads as nothing
//             installed and is never written over (Reads::TooNew).
//   Record    status, by, why, version; files = what lies in place, install-root relative, "/"-separated; source = where it came from; passed =
//             the last run that counts for these files with that core and driver, and the methods that ran; moving = its files are being exchanged (nothing of it
//             may be loaded; the updater finishes or undoes it); trying = new files, loaded but not proven; lost = starts
//             a player did not come back from, the last one of each method on each card: the method is tried again, and only the next one in a row refuses it (Fold);
//             refused = files that failed here: one method of the part, or with no method named the whole part,
//             never offered again for that core, driver and card. The self-test's word on a method stands on its card until the self-test says another one, also
//             with a new core or driver: it is asked again then, and no player tries it meanwhile. The one home of a refusal, whoever found it: a player that did
//             not come back (Fold), a trial of new files (newest.h), the self-test (tested.h); tested = the cards a release tested it on.
//             Words and members this version does not know are kept as read and written back; an unknown status is never "installed".
//   Judge     may this file (Judge with a path: the one the caller is about to load) or this whole part be loaded. Without a hash only the
//             sizes are compared (a report); before a load the caller gives the hash, so a half file or another's file is refused.
//   Note      a player's own word on a part it ran, one small file per process and part below the data root. The core's host writes "started" before the part
//             is opened, "passed" or "failed" after. Fold takes the notes into the records: the updater writes the result, the core uses it as it starts.
#pragma once
#include "../install_root.h"
#include "../json.h"
#include "../../base/sha256.h"
#include "../../base/utf8.h"
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <map>
#include <sstream>
#include <string>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace pm { namespace components {
namespace fs = std::filesystem;
inline constexpr int kRecordNow = 4, kRecordOldest = 1;   // now: up by one with every addition; oldest: only when something goes or changes meaning

enum class Status { Installed, Removed, Failed, Wanted, Unknown };
enum class By { Auto, User };
inline constexpr const char* kStatus[] = { "installed", "removed", "failed", "wanted" };
inline constexpr const char* kBy[] = { "auto", "user" };
inline bool SameText(std::string_view a, std::string_view b) { return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return std::tolower(uint8_t(x)) == std::tolower(uint8_t(y)); }); }

using Members = std::vector<std::pair<std::string, JValue>>;   // what a newer version wrote, as read
struct File { std::string path; uint64_t size = 0; std::string sha256; Members rest; };
using Ran = std::map<std::string, std::vector<std::string>>;
struct Passed { std::string core, driver, date; Members rest; Ran methods; };   // methods: which ran with that core and driver (names of the catalogue's `methods`), by card ("" = on one nobody named); none = not known
struct Refusal {   // files: FilesId of the ones that failed; process: the player; method: "" = the whole part; card: "" = whichever
    std::string files, version, core, driver, date, why, process, method; Members rest; std::string card;
    bool judged() const { return process.empty() && !method.empty(); }   // the self-test's word on one method (tested.h), not a player's
};
struct Before { std::string version, source; std::vector<File> files; Passed passed; Members rest; };   // the set the last exchange took out: it lies in previous/<part>
struct Record {
    Status status = Status::Unknown; By by = By::Auto; std::string why, version;   // version: of the files this record's operation put there ("" = not recorded)
    std::string source; std::vector<File> files; Passed passed; bool moving = false, trying = false; std::vector<Refusal> lost, refused; std::vector<std::string> tested; std::optional<Before> was;
    std::string statusWord, byWord;   // an unknown word, as read
    Members rest;
    Record() = default;
    explicit Record(Status s, By b, std::string w = "") { Set(s, b, std::move(w)); }   // explicit: a record that is there is changed by Set, never replaced (what it keeps would go)
    void Set(Status s, By b, std::string w)
    {
        status = s; by = b; why = std::move(w); statusWord.clear(); byWord.clear();
        if (s == Status::Installed || s == Status::Failed) return;   // failed: the files from before may still be there, whole
        version.clear(); source.clear(); files.clear(); passed = {}; lost.clear(); tested.clear(); was.reset(); moving = trying = false;
    }
};
struct State : std::map<std::string, Record> {
    using Base = std::map<std::string, Record>;
    using Base::Base;
    int now = kRecordNow, oldest = kRecordOldest; JValue newest; Members rest;   // newest: read and written by taken.h alone
};
inline std::string Word(const Record& r) { return r.status == Status::Unknown ? r.statusWord : kStatus[int(r.status)]; }
inline std::string ByWord(const Record& r) { return r.byWord.empty() ? kBy[int(r.by)] : r.byWord; }

// ------------------------------------------------------------------ the text form
namespace record_text {
inline std::string Str(const JValue& o, const char* key) { const JValue* v = o.get(key); return v && v->type == JValue::String ? v->s : ""; }
inline int Int(const JValue& o, const char* key, int none) { const JValue* v = o.get(key); return v && v->type == JValue::Number ? int(v->n) : none; }
inline std::vector<std::string> Strs(const JValue& o, const char* key) { std::vector<std::string> r; const JValue* v = o.get(key); if (v) for (const JValue& x : v->a) r.push_back(x.s); return r; }
// the members of o that are not of the known names and types
inline Members Rest(const JValue& o, std::initializer_list<std::pair<std::string_view, JValue::Type>> known)
{
    Members r;
    for (const auto& m : o.o) if (std::none_of(known.begin(), known.end(), [&](const auto& k) { return k.first == m.first && k.second == m.second.type; })) r.push_back(m);
    return r;
}
struct Out {   // one object; what was read and not known follows what is known
    std::string t = "{"; std::vector<std::string> keys;
    Out& raw(const std::string& key, const std::string& value) { t += (keys.empty() ? "\"" : ", \"") + JsonEscape(key) + "\": " + value; keys.push_back(key); return *this; }
    Out& text(const char* key, const std::string& v, bool always = false) { return v.empty() && !always ? *this : raw(key, "\"" + JsonEscape(v) + "\""); }
    std::string end(const Members& rest) { for (const auto& m : rest) if (std::find(keys.begin(), keys.end(), m.first) == keys.end()) raw(m.first, JsonText(m.second)); return t + "}"; }
};
template <class T, class F> std::string List(const std::vector<T>& v, const F& one) { std::string t = "["; for (const T& x : v) t += (t.size() > 1 ? ", " : "") + one(x); return t + "]"; }
inline std::string Words(const std::vector<std::string>& v) { return List(v, [](const std::string& c) { return "\"" + JsonEscape(c) + "\""; }); }
}  // namespace record_text

namespace record_text {
// a set of files: the part's own, and the one before it
template <class R> void SetFrom(const JValue& v, R& r)
{
    constexpr auto S = JValue::String;
    r.version = Str(v, "version"); r.source = Str(v, "source");
    if (const JValue* l = v.get("files")) for (const JValue& f : l->a) { const JValue* n = f.get("size"); r.files.push_back({ Str(f, "path"), n ? uint64_t(n->n) : 0, Str(f, "sha256"), Rest(f, { { "path", S }, { "size", JValue::Number }, { "sha256", S } }) }); }
    if (const JValue* p = v.get("passed")) {
        r.passed = { Str(*p, "core"), Str(*p, "driver"), Str(*p, "date"), Rest(*p, { { "core", S }, { "driver", S }, { "date", S }, { "methods", JValue::Array }, { "cards", JValue::Object } }), {} };
        if (auto any = Strs(*p, "methods"); !any.empty()) r.passed.methods[""] = std::move(any);
        if (const JValue* cards = p->get("cards")) for (const auto& [card, l] : cards->o) if (!card.empty()) for (const JValue& m : l.a) r.passed.methods[card].push_back(m.s);
    }
}
template <class R> Out& SetText(Out& o, const R& r)
{
    o.text("version", r.version).text("source", r.source);
    if (!r.files.empty()) o.raw("files", List(r.files, [](const File& f) { return Out().text("path", f.path, true).raw("size", std::to_string(f.size)).text("sha256", f.sha256, true).end(f.rest); }));
    Out ran; ran.text("core", r.passed.core).text("driver", r.passed.driver).text("date", r.passed.date); Out cards;
    for (const auto& [card, l] : r.passed.methods) card.empty() ? ran.raw("methods", Words(l)) : cards.raw(card, Words(l));   // methods: on a card nobody named; cards: by card
    if (!cards.keys.empty()) ran.raw("cards", cards.end({}));
    if (const std::string p = ran.end(r.passed.rest); p != "{}") o.raw("passed", p);
    return o;
}
}  // namespace record_text
inline Refusal RefusalFrom(const JValue& f)
{
    using namespace record_text;
    constexpr auto S = JValue::String;
    return { Str(f, "files"), Str(f, "version"), Str(f, "core"), Str(f, "driver"), Str(f, "date"), Str(f, "why"), Str(f, "process"), Str(f, "method"),
             Rest(f, { { "files", S }, { "version", S }, { "core", S }, { "driver", S }, { "date", S }, { "why", S }, { "process", S }, { "method", S }, { "card", S } }), Str(f, "card") };
}
inline std::string RefusalText(const Refusal& f)
{
    return record_text::Out().text("files", f.files, true).text("version", f.version).text("core", f.core).text("driver", f.driver).text("date", f.date).text("why", f.why).text("process", f.process).text("method", f.method).text("card", f.card).end(f.rest);
}
inline Record RecordFrom(const JValue& v)
{
    using namespace record_text;
    constexpr auto S = JValue::String, A = JValue::Array, B = JValue::Bool, O = JValue::Object;
    Record r; const std::string st = Str(v, "status"), by = Str(v, "by");
    for (size_t i = 0; i < std::size(kStatus); i++) if (st == kStatus[i]) r.status = Status(i);
    if (r.status == Status::Unknown) r.statusWord = st;
    r.by = by.empty() || by == kBy[0] ? By::Auto : By::User;   // an unknown word: not ours to take out, as a user's
    if (by != kBy[0] && by != kBy[1]) r.byWord = by;
    SetFrom(v, r);
    if (const JValue* w = v.get("was"); w && w->type == O) { r.was.emplace(); SetFrom(*w, *r.was); r.was->rest = Rest(*w, { { "version", S }, { "source", S }, { "files", A }, { "passed", O } }); }
    r.why = Str(v, "why"); r.moving = v.boolean("moving"); r.trying = v.boolean("trying"); r.tested = Strs(v, "tested");
    for (const auto& [key, list] : { std::pair{ "lost", &r.lost }, { "refused", &r.refused } }) if (const JValue* l = v.get(key)) for (const JValue& f : l->a) list->push_back(RefusalFrom(f));
    r.rest = Rest(v, { { "status", S }, { "by", S }, { "why", S }, { "version", S }, { "source", S }, { "moving", B }, { "trying", B }, { "tested", A }, { "files", A }, { "passed", O }, { "lost", A }, { "refused", A }, { "was", O } });
    return r;
}
inline std::string RecordText(const Record& r)
{
    using namespace record_text;
    Out o; o.text("status", Word(r), true).text("by", ByWord(r), true).text("why", r.why, true);
    SetText(o, r);
    if (r.was) { Out w; o.raw("was", SetText(w, *r.was).end(r.was->rest)); }
    if (r.moving) o.raw("moving", "true");
    if (r.trying) o.raw("trying", "true");
    if (!r.lost.empty()) o.raw("lost", List(r.lost, RefusalText));
    if (!r.refused.empty()) o.raw("refused", List(r.refused, RefusalText));
    if (!r.tested.empty()) o.raw("tested", Words(r.tested));
    return o.end(r.rest);
}
enum class Reads { Yes, No, TooNew };   // No: no record file, or a damaged one
inline Reads StateFrom(const std::string& text, State& s)
{
    JValue v; std::string err;
    if (!JsonParse(text, v, err) || v.type != JValue::Object) return Reads::No;
    if (record_text::Int(v, "oldest", kRecordOldest) > kRecordNow) return Reads::TooNew;
    const JValue* recs = v.get("records");
    if (!recs || recs->type != JValue::Object) return Reads::No;
    for (const auto& [id, r] : recs->o) s[id] = RecordFrom(r);
    s.now = std::max(kRecordNow, record_text::Int(v, "now", kRecordNow)); s.oldest = record_text::Int(v, "oldest", kRecordOldest);
    if (const JValue* n = v.get("newest")) s.newest = *n;
    s.rest = record_text::Rest(v, { { "now", JValue::Number }, { "oldest", JValue::Number }, { "newest", JValue::Object }, { "records", JValue::Object } });
    return Reads::Yes;
}
inline std::string StateText(const State& s)
{
    std::string recs = "{";
    for (const auto& [id, r] : s) recs += std::string(recs.size() > 1 ? ",\n" : "\n") + "  \"" + JsonEscape(id) + "\": " + RecordText(r);
    record_text::Out o; o.raw("now", std::to_string(s.now)).raw("oldest", std::to_string(s.oldest));
    if (s.newest.type == JValue::Object) o.raw("newest", JsonText(s.newest));
    return o.raw("records", recs + "\n}").end(s.rest) + "\n";
}
inline std::string ReadText(const fs::path& p, bool& there)
{
    std::ifstream in(p, std::ios::binary); there = bool(in);
    std::stringstream b; if (in) b << in.rdbuf();
    return b.str();
}

// ------------------------------------------------------------------ the answer
struct Installed { fs::path root; State records; };
inline fs::path RecordFile(const fs::path& root, const char* end = "") { return (root / install_root::kComponentsStateJsonA).concat(end); }
// the records of an install, to read; a lost or damaged file: its backup (older: what it names is compared with the disk all the same)
inline Installed ReadInstalled(const fs::path& root)
{
    Installed in{ root, {} };
    bool there = false;
    if (StateFrom(ReadText(RecordFile(root), there), in.records) == Reads::No) StateFrom(ReadText(RecordFile(root, ".bak"), there), in.records);
    return in;
}
// one number for a set of files: what a refusal and a note are about
inline std::string FilesId(const std::vector<File>& files)
{
    std::vector<std::string> l; for (const File& f : files) l.push_back(f.path + " " + f.sha256 + "\n");
    for (std::string& x : l) for (char& c : x) c = char(std::tolower(uint8_t(c)));
    std::sort(l.begin(), l.end());
    Sha256 h; for (const std::string& x : l) h.Update(x.data(), x.size());
    return h.HexUpper();
}
inline std::string FilesId(const Record& r) { return FilesId(r.files); }
struct On { std::string core, driver, card; };   // what runs the part now; "" = any. card: the maker's and the device's number (adapter.h CardText)
using HashOf = std::function<std::string(const fs::path&)>;   // a file's SHA-256 in hex, "" = not readable
enum class Use { Yes, Missing, Moving, Refused, Foreign };   // Moving: for the core itself = no PushMPC at this start, the updater is started
struct Verdict { Use use = Use::Missing; std::string why; explicit operator bool() const { return use == Use::Yes; } };

inline bool Fits(const std::string& said, const std::string& now) { return said.empty() || now.empty() || said == now; }
// of Passed: Pass = these ran there, its one writer (the list is about one core and one driver); RanOn = did this method run on that card; Forget = it did not after all
inline void Pass(Passed& p, const On& on, const std::string& date, const std::vector<std::string>& ran) {
    if (p.core != on.core || p.driver != on.driver) p.methods.clear();
    p.core = on.core; p.driver = on.driver; p.date = date;
    for (const std::string& m : ran) if (auto& l = p.methods[on.card]; std::find(l.begin(), l.end(), m) == l.end()) l.push_back(m);
}
inline bool RanOn(const Passed& p, const On& on, const std::string& method) {
    return p.core == on.core && p.driver == on.driver && std::any_of(p.methods.begin(), p.methods.end(), [&](const auto& c) { return Fits(c.first, on.card) && std::find(c.second.begin(), c.second.end(), method) != c.second.end(); });
}
inline void Forget(Passed& p, const std::string& card, const std::string& method) { std::erase_if(p.methods, [&](auto& c) { return Fits(c.first, card) && (std::erase(c.second, method), c.second.empty()); }); }
inline bool Covers(const Refusal& x, const std::string& files, const On& on) { return Fits(x.card, on.card) && (x.judged() || (SameText(x.files, files) && Fits(x.core, on.core) && Fits(x.driver, on.driver))); }
// what keeps the part, or this method of it, from running on this card; null = nothing does
inline const Refusal* Barred(const std::vector<Refusal>& refused, const std::string& files, const On& on, std::string_view method = {})
{
    for (const Refusal& x : refused) if ((x.method.empty() || x.method == method) && Covers(x, files, on)) return &x;
    return nullptr;
}
// the same while nobody has named a card: what was found on no card in particular counts wherever it fits, what was found on one only when no card is left
inline const Refusal* Barred(const std::vector<Refusal>& refused, const std::string& files, const std::vector<On>& cards, std::string_view method = {})
{
    const Refusal* no = nullptr; bool all = true;
    for (const On& c : cards) { const Refusal* x = Barred(refused, files, c, method); if (x && x->card.empty()) return x; if (x) no = x; else all = false; }
    return all ? no : nullptr;
}
// the part's record, before any file is looked at. on: one card, or all of this PC's (Barred)
template <class Where = On> Verdict Judge(const Record* r, const Where& on = {}, std::string_view method = {})   // method: also whether this one of its methods is refused
{
    if (!r || r->status == Status::Removed || r->status == Status::Wanted) return { Use::Missing, "not installed" };
    if (r->status == Status::Unknown) return { Use::Missing, "its record was written by a newer PushMPC (" + r->statusWord + ")" };
    if (r->moving) return { Use::Moving, "its files are being exchanged" };
    if (r->files.empty()) return { Use::Missing, "its record names no files: Repair writes them" };
    const Refusal* x = r->refused.empty() ? nullptr : Barred(r->refused, FilesId(*r), on, method);
    return x ? Verdict{ Use::Refused, x->why } : Verdict{ Use::Yes, "" };
}
inline Verdict Judge(const File& f, const fs::path& at, const HashOf& hash)
{
    std::error_code e; const uint64_t size = fs::file_size(at, e);
    if (e) return { Use::Missing, f.path + " is not there" };
    if (size != f.size) return { Use::Foreign, f.path + " has " + std::to_string(size) + " bytes, the record says " + std::to_string(f.size) };
    if (hash && (f.sha256.empty() || !SameText(hash(at), f.sha256))) return { Use::Foreign, f.path + " is not the file the record names" };
    return { Use::Yes, "" };
}
inline std::string Slashes(std::string p) { std::replace(p.begin(), p.end(), '\\', '/'); return p; }
inline const Record* Find(const State& s, const std::string& part) { const auto r = s.find(part); return r == s.end() ? nullptr : &r->second; }
// this file of the part, at the path that is loaded; at = empty: every file of the part
template <class Where = On> Verdict Judge(const Installed& in, const std::string& part, const fs::path& at, const HashOf& hash, const Where& on = {})
{
    const Record* r = Find(in.records, part);
    Verdict v = Judge(r, on); if (!v) return v;
    const std::string rel = at.empty() ? "" : Slashes(stored::Text(at.lexically_normal().lexically_relative(in.root.lexically_normal())));
    bool named = at.empty();
    for (const File& f : r->files) if (at.empty() || SameText(f.path, rel)) { named = true; if (v = Judge(f, in.root / stored::Path(f.path), hash); !v) return v; }
    return named ? v : Verdict{ Use::Foreign, stored::Text(at.filename()) + " is not a file of " + part };
}
// where the part's file of this name lies; empty = its record names none
inline fs::path FileOf(const Installed& in, const std::string& part, std::string_view name)
{
    if (const Record* r = Find(in.records, part)) for (const File& f : r->files) if (SameText(std::string_view(f.path).substr(f.path.rfind('/') + 1), name)) return (in.root / stored::Path(f.path)).make_preferred();
    return {};
}

// ------------------------------------------------------------------ a player's notes
inline constexpr const char* kNotesFolder = "parts/notes";   // below the data root
inline constexpr const char* kStarted = "started", * kPassed = "passed", * kFailed = "failed";
// process: "<pid>-<its start time>" (a pid alone is used again); method: which of the part's methods ran, "" = the part itself was loading, on no card yet; files: FilesId of the record the
// player read; date: ISO, UTC. The next word of a process on the same method takes the place of its last one; passed: the date of a pass it had before
struct Note { std::string part, process, state, method, files, core, driver, date, why, passed, card; };   // card: the one it ran on ("" also in a note from before 12-22); why: of a failure; of a pass: what the method says it runs on
inline fs::path NotePath(const fs::path& dataRoot, const Note& n) { return dataRoot / kNotesFolder / stored::Path(n.part + (n.method.empty() ? "" : "." + n.method) + "." + n.process + ".json"); }
inline std::string NoteText(const Note& n)
{
    return record_text::Out().text("part", n.part).text("process", n.process).text("state", n.state).text("method", n.method).text("files", n.files).text("core", n.core).text("driver", n.driver).text("date", n.date).text("why", n.why).text("passed", n.passed).text("card", n.card).end({}) + "\n";
}
inline bool NoteFrom(const std::string& text, Note& n)
{
    using record_text::Str;
    JValue v; std::string err;
    if (!JsonParse(text, v, err)) return false;
    n = { Str(v, "part"), Str(v, "process"), Str(v, "state"), Str(v, "method"), Str(v, "files"), Str(v, "core"), Str(v, "driver"), Str(v, "date"), Str(v, "why"), Str(v, "passed"), Str(v, "card") };
    return !n.part.empty() && !n.process.empty();
}
// written whole or not at all: a crash in between leaves the note from before
inline bool WriteNote(const fs::path& dataRoot, const Note& n)
{
    const fs::path at = NotePath(dataRoot, n), tmp = fs::path(at).concat(".new"); std::error_code e;
    fs::create_directories(at.parent_path(), e);
    { std::ofstream o(tmp, std::ios::binary | std::ios::trunc); o << NoteText(n); if (!o.flush()) return false; }
    fs::rename(tmp, at, e);
    if (!e) return true;
    fs::remove(tmp, e);
    return false;
}
// a closing (the player ends in order, or the filter gives up an open it does not wait for) takes a start without a word with it, unless the start had gone
// wrong by then: the part's code crashed, the closing comes from inside it, or it has been in there for longer than any start takes. A film closed early is
// no failed start. The same number bounds an open in the filter (routes/dshow/src/PushMpcReload.h Limits); measured 12-16 on an RTX 5090: 0.4 to 4 s
inline constexpr uint64_t kStuckMs = 20000;
inline bool WentWrong(bool crashed, bool fromInside, uint64_t insideMs) { return crashed || fromInside || insideMs > kStuckMs; }
struct NoteFile { fs::path at; Note note; };
inline std::vector<NoteFile> ReadNotes(const fs::path& dataRoot)   // one that cannot be read is left for the next time
{
    std::vector<NoteFile> r; std::error_code e;
    for (fs::directory_iterator i(dataRoot / kNotesFolder, e), none; !e && i != none; i.increment(e)) {
        Note n; bool there = false;
        if (i->path().extension() == ".json" && NoteFrom(ReadText(i->path(), there), n)) r.push_back({ i->path(), n });
    }
    return r;
}
// the notes into the records, the oldest first; the ones that have said all they can (the updater deletes them). A start whose process is gone
// without a word is lost (a player that closes takes such a note with it: WentWrong, method_host.cpp), unless the method had passed in that process
// before: then it works. One is no proof: it is kept in `lost` and the method is tried
// again; the next one in a row, with the same files, core, driver and card and no passed between them, refuses that method, or the part when it was lost
// while the part itself was loading. An open that came back and said no (`failed`) bars nothing: the next start asks again; it is in the answer for
// the updater, which may have a new version on trial. A pass takes a player's refusal back, never the self-test's: a player says that a method starts, not
// what its picture is like. A note that is folded again changes nothing. A note about other files than the record's says
// nothing about what is there. The marks stay as they are
inline std::vector<NoteFile> Fold(State& s, std::vector<NoteFile> notes, const std::function<bool(const std::string& process)>& alive)
{
    std::stable_sort(notes.begin(), notes.end(), [](const NoteFile& a, const NoteFile& b) { return a.note.date < b.note.date; });
    std::vector<NoteFile> done;
    for (const NoteFile& f : notes) {
        const Note& n = f.note; const bool runs = alive(n.process);
        const bool passed = n.state == kPassed, lost = n.state == kStarted && !runs && n.passed.empty();
        if (!passed && n.state != kFailed && runs) continue;
        done.push_back(f);
        const auto r = s.find(n.part);
        if (r == s.end() || r->second.files.empty() || !SameText(n.files, FilesId(r->second))) continue;
        Record& x = r->second;
        const auto about = [&](const Refusal& y) { return SameText(y.files, n.files) && y.core == n.core; };
        const auto here = [&](const Refusal& y) { return y.method == n.method && Fits(y.card, n.card); };
        const auto same = [&](const Refusal& y) { return about(y) && y.driver == n.driver && here(y); };
        if (passed || !n.passed.empty()) {   // it ran: so did the part's loading
            for (auto* list : { &x.lost, &x.refused }) std::erase_if(*list, [&](const Refusal& y) { return (same(y) && !y.judged()) || (about(y) && y.method.empty()); });
            Pass(x.passed, { n.core, n.driver, n.card }, passed ? n.date : n.passed, n.method.empty() ? std::vector<std::string>{} : std::vector{ n.part + "/" + n.method });
        }
        if (!lost) continue;
        const std::string name = n.method.empty() ? "" : n.method + ": ";
        Refusal one{ n.files, x.version, n.core, n.driver, n.date, name + "the player ended while it was starting", n.process, n.method, {}, n.card };
        const auto before = std::find_if(x.lost.begin(), x.lost.end(), here);
        if (before == x.lost.end()) { x.lost.push_back(std::move(one)); continue; }
        if (!same(*before)) { *before = std::move(one); continue; }
        if (before->process == n.process || n.date <= before->date) continue;   // not a later start
        x.lost.erase(before);
        if (x.passed.core == n.core && x.passed.driver == n.driver) if (Forget(x.passed, n.card, n.part + "/" + n.method); n.method.empty() || x.passed.methods.empty()) x.passed = {};
        std::erase_if(x.refused, same);
        one.why = name + "the player ended twice in a row while it was starting";
        x.refused.push_back(std::move(one));
    }
    return done;
}
} }  // namespace pm::components
