// logic/update/mover.h: the ONE mover of installed files, for the update loop's units (update.h Apply) and the component engine's rows (operations.h).
// It exchanges any list of files of any number of parts: all of them or none, whatever breaks off. Pure: std only; the disk is the host's (Fs).
//   Leg      one part in the exchange: new files (rel, hash, where each was staged) and the old ones that go (rel), below `base`. The old ones go to
//            `slot`, with their paths, one version deep. asks = the folders whose programs in use hold the part.
//   Leaves   (the one rule of what goes, for units and rows; Setup's Remove-PartFiles is its twin): the files the installed part's own list names, and a file that lies exactly
//            where a new one goes. Anything else below `base` is the user's: not moved, hashed or deleted, and its folder stays. A file in the way that no list names, and a
//            listed text a person changed, is theirs too: it goes beside its place as <name>.yours and stays for good; only a way back puts it in its place again.
//            So `slot` never holds a file of the user's, and the older slot can go.
//   Journal  <root>/<kMovingJson>: the legs, written whole before the first move, gone after the last thing is done. While it is there no other exchange of its parts or files begins. One of
//            others may, beside one that waits for a program to close: its legs join the journal with the next number (Leg turn) and leave it with its end. Each exchange is ended by itself, the
//            later ones first (Later): none waits for another's program, goes back with it, or has a file or a record of it. (An updater that does not know the number ends them all as one.)
//   Marks    two words in the parts' record (Marker, the host's): `moving` from before the first move until after the last: a loader does not load such a
//            part, and starts the updater. Then `trying`: the new files, not proven yet. A loader asks before it loads and once more when it has the module,
//            and the mover asks who holds the files after the mark stands: so either sees the other, whichever comes first.
//   Go       in: every old file base -> slot.new, then every new one from its staged place -> base. A move that fails turns all legs back.
//   Back     the new files go to where they were staged, then the old ones take their places. Also after a check that failed (update.h).
//   Try      a leg whose new files are to be judged: in as In, and the journal stays open until Keep or Back has the verdict. No verdict after a break = it goes back, whoever reads
//            the journal. (An updater that does not know the word ends it as In.)
//   End      slot.new takes slot's name (only now does the older version go; Leg older: what lies in slot stays and gets what it lacks), then the journal goes.
//   After a break: Open reads the journal. All new files are still found, by their hashes, in place or staged = Go goes on; else back. A leg that was on its
//            way back goes back in any case. Each move is a rename: done or not done, and an old file that lies in slot.new has left its place.
//   Going back later is an exchange whose new files lie in slot: what is there now becomes the one to go back to.
#pragma once
#include "../../base/utf8.h"
#include "../install_root.h"
#include "../json.h"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace pm { namespace update {
namespace fs = std::filesystem;

inline bool EqI(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++) if ((a[i] | 32) != (b[i] | 32)) return false;
    return true;
}
// who uses files now. unsaid: why the system did not tell; that counts as somebody, whom no page can name and nobody can be asked to close
inline constexpr const char* kNotInTime = "this system did not say in time which programs use its files", * kNotAsked = "this system does not say which programs use its files",
    * kNotEnded = "an earlier exchange of its files is not ended yet";
struct Users {
    std::string who; const char* unsaid = nullptr;
    Users(std::string names = "") : who(std::move(names)) {}
    explicit operator bool() const { return unsaid || !who.empty(); }
    bool Nameless() const { return unsaid && who.empty(); }
    std::string Why() const { return Nameless() ? unsaid : "in use by " + who; }
};
struct Fs {
    virtual bool Move(const fs::path& from, const fs::path& to) = 0;   // a file or a folder, to a name that is free; its folder is made where it is missing
    virtual bool Exists(const fs::path& p) = 0;   // a file or a folder
    virtual void Remove(const fs::path& p) = 0;
    virtual bool RemoveFile(const fs::path&) { return false; }   // one file, never a folder; missing = removed; false = not removed
    virtual std::string Hash(const fs::path& file) = 0;   // SHA-256 hex in the updater; "" = no such file
    // One question for all that is about to change: a folder stands for the program files in and below it (who runs the part), a file for itself, whatever holds it. Asked anew each time
    virtual Users Holders(const std::vector<fs::path>&) { return {}; }
    // Who plays a video with PushMPC now, by the records of what plays: a cheap look
    virtual Users Films() { return {}; }
    // A player that runs with PushMPC's files now, whichever they are: those, and every program that has one of them open. It may have read a part's files and closed them, so none of them names it
    virtual Users Playing() { return Films(); }
    virtual bool Write(const fs::path& to, const std::string& text) {   // the whole file or none of it
        std::error_code e; const fs::path n = fs::path(to).concat(".new");
        { std::ofstream o(n, std::ios::binary | std::ios::trunc); o << text; if (!o.flush()) { o.close(); fs::remove(n, e); return false; } }
        fs::rename(n, to, e); return !e;
    }
    virtual ~Fs() = default;
};
// every file below a folder, relative to it
inline std::vector<fs::path> FilesBelow(const fs::path& dir) {
    std::vector<fs::path> r; std::error_code e;
    for (fs::recursive_directory_iterator i(dir, e), none; !e && i != none; i.increment(e)) if (!i->is_directory(e)) r.push_back(i->path().lexically_relative(dir));
    return r;
}
// a path as the journal holds it, "/"-separated
inline std::string Slashed(const fs::path& p) { std::string t = stored::Text(p); if (fs::path::preferred_separator != '/') std::replace(t.begin(), t.end(), '\\', '/'); return t; }
// two spellings of one file have one key (the system that writes '\' takes any case)
inline std::string Key(const fs::path& p) { std::string t = Slashed(p); if (fs::path::preferred_separator != '/') for (char& c : t) if (c >= 'A' && c <= 'Z') c = char(c + ('a' - 'A')); return t; }

struct NewFile { fs::path rel; std::string sha256; fs::path from; };   // from: where it was staged, below the root; empty = <leg dir>/rel
enum class Way { In, Back, Keep, Try };   // Keep: it stands, its slot is still to change its name
inline constexpr const char* kWays[] = { "in", "back", "keep", "try" };
struct Leg { std::string id, version, base, slot, dir; std::vector<std::string> asks; std::vector<NewFile> in; std::vector<fs::path> out, drop; Way way = Way::In; std::map<std::string, fs::path> yours; bool older = false; int turn = 0; };   // all paths below the root; drop: files this change makes out of date; turn: which exchange of the journal it is of; yours: Key of an old one that is the user's -> its new name
using Marker = std::function<bool(const std::vector<std::string>& ids, bool moving, std::optional<bool> trying)>;   // all ids in one write; trying: nullopt = as it is; false = not written
struct OwnFile { fs::path rel; std::string sha256; };   // as the installed part's list names it; "" = its bytes are not compared
inline bool ByHand(const fs::path& rel) {   // the kinds of file a person edits: a program that differs is a damaged one
    const std::string e = Key(rel.extension());
    for (const char* x : install_root::kByHandA) if (e == x) return true;
    return false;
}
inline bool Program(const fs::path& rel) {   // the kinds a system loads as a program: a part that runs is known by them
    const std::string e = Key(rel.extension());
    for (const char* x : install_root::kProgramsA) if (e == x) return true;
    return false;
}
// l.in stands; all: the whole old list goes (a unit), else only what lies in the way and what is said to go (goes: Keys; a row: the other files of the folder stay as they are)
inline void Leaves(Leg& l, const fs::path& root, const std::vector<OwnFile>& had, bool all, Fs& f, const std::set<std::string>& goes = {}) {
    const fs::path base = root / l.base; std::set<std::string> in, taken; std::map<std::string, const OwnFile*> list;
    for (const NewFile& n : l.in) in.insert(Key(n.rel));
    for (const OwnFile& o : had) list[Key(o.rel)] = &o;
    const auto yours = [&](const fs::path& rel) {
        fs::path to; for (int n = 1; to.empty() || f.Exists(base / to) || in.count(Key(to)) || taken.count(Key(to)); n++) to = fs::path(rel).concat(n == 1 ? ".yours" : ".yours" + std::to_string(n));
        taken.insert(Key(to)); l.yours[Key(rel)] = to; };
    const auto leave = [&](const fs::path& rel, const OwnFile* o) {
        if (!f.Exists(base / rel)) return;
        l.out.push_back(rel);
        if (!o || (!o->sha256.empty() && ByHand(rel) && !EqI(f.Hash(base / rel), o->sha256))) yours(rel); };
    for (const auto& [key, o] : list) if (all || in.count(key) || goes.count(key)) leave(o->rel, o);
    for (const NewFile& n : l.in) if (!list.count(Key(n.rel))) leave(n.rel, nullptr);
}
enum class Went { Done, Held, Back };   // Held: not now (why), the journal says whether something is left to do; Back: all as it was (why)

struct Mover {
    fs::path root; Fs& f; Marker mark; std::vector<Leg> legs; Users who; std::string why, stuck; bool unkept = false;   // who: uses files of it; stuck: the file that could not be moved; unkept: it is no file of it, but a list of ours that could not be written

    std::vector<Leg> rest = {};   // the journal's other exchanges: no part and no file of theirs is in this one

    // what an earlier run left behind, its first exchange (the later ones: Later); false = nothing
    bool Open() { if (!Read(legs)) return false; Take(First(legs)); return true; }
    int Next() const { int t = 0; for (const Leg& l : rest) t = (std::max)(t, l.turn + 1); return t; }   // the number of one that begins beside rest
    // the exchanges that began beside the first one, each ended by itself. Held: one of them waits too, for a program of its own (who, why)
    Went Later() {
        Went r = Went::Done; std::vector<Leg> all; Read(all); std::set<int, std::greater<>> turns; for (const Leg& l : all) turns.insert(l.turn);
        for (const int turn : turns) if (turn != *turns.rbegin()) {
            Mover m{ root, f, mark }; if (m.Read(m.legs)) m.Take(turn); if (m.legs.empty()) continue;
            const Went went = m.Go(true); if (went == Went::Done) m.End(); else if (went == Went::Held) r = went, who = m.who, why = m.why;
        }
        return r;
    }
    bool Read(std::vector<Leg>& to) const {
        std::ifstream in(Journal(), std::ios::binary); if (!in) return false;
        std::stringstream text; text << in.rdbuf(); JValue v; std::string err;
        const JValue* list = JsonParse(text.str(), v, err) ? v.get("legs") : nullptr;
        for (const JValue& x : list ? list->a : std::vector<JValue>{}) {
            Leg l{ x.str("id"), x.str("version"), x.str("base"), x.str("slot"), x.str("dir") };
            for (int w = 0; w < int(std::size(kWays)); w++) if (x.str("way") == kWays[w]) l.way = Way(w);
            if (l.way == Way::Try) l.way = Way::Back;   // nobody is left who could say a verdict
            l.older = x.boolean("older"); if (const JValue* n = x.get("turn")) l.turn = int(n->n);
            const auto each = [&](const char* key, auto take) { if (const JValue* a = x.get(key)) for (const JValue& n : a->a) take(n); };
            each("asks", [&](const JValue& n) { l.asks.push_back(n.s); });
            each("in", [&](const JValue& n) { l.in.push_back({ stored::Path(n.str("rel")), n.str("sha256"), stored::Path(n.str("from")) }); });
            each("out", [&](const JValue& n) { l.out.push_back(stored::Path(n.s)); });
            each("drop", [&](const JValue& n) { l.drop.push_back(stored::Path(n.s)); });
            each("yours", [&](const JValue& n) { l.yours[Key(stored::Path(n.str("rel")))] = stored::Path(n.str("to")); });
            to.push_back(std::move(l));
        }
        return true;
    }
    // the exchange; resumed: the legs are the journal's
    Went Go(bool resumed) {
        if (!resumed) {
            if (f.Exists(Journal()) && !Beside()) return Not("another exchange is not ended yet", Went::Held);
            for (const Leg& l : legs) if (f.Remove(Kept(l)); f.Exists(Kept(l))) return Not("an older exchange's files could not be removed", Went::Back);
            if (!Save()) return Unkept("the list of its files could not be written", Went::Back);
        }
        if (!mark(Ids(), true, {})) { if (!resumed) Drop(); return Unkept("the record could not be written", resumed ? Went::Held : Went::Back); }
        if (who = Holders(); who) { if (!resumed) Drop(); return Not(who.Why(), Went::Held); }
        bool go = true;
        if (resumed) for (const Leg& l : legs) go = go && (l.way != Way::In || Whole(l));   // all or none, so asked of all before the first move
        for (const Leg& l : legs) go = go && (!Goes(l) || Forward(l));
        if (!go) { for (Leg& l : legs) if (Goes(l)) l.way = Way::Back; Save(); }
        if (!Return()) return Went::Held;
        if (!go) { if (resumed) mark(Ids(), false, false), Close(); else Drop(); return Not("cannot move", Went::Back); }   // resumed: the records may say the new files by now
        for (const Leg& l : legs) if (Goes(l)) for (const fs::path& d : l.drop) f.RemoveFile(root / d);
        Say(Way::Back, false); Say(Way::Keep, {}); Say(Way::In, true); Say(Way::Try, true);
        return Went::Done;
    }
    // these parts go back to what was there (a check failed); Held: somebody opened the new ones meanwhile, the next run does it
    Went Back(const std::vector<std::string>& ids) {
        for (Leg& l : legs) if (std::find(ids.begin(), ids.end(), l.id) != ids.end()) l.way = Way::Back;
        Save();
        if (!mark(ids, true, {})) return Unkept("the record could not be written", Went::Held);
        if (who = Holders(Way::Back); who) return Not(who.Why(), Went::Held);
        if (!Return()) return Went::Held;
        return mark(ids, false, false) ? Went::Done : Unkept("the record could not be written", Went::Held);
    }
    bool Keep() {   // the new files stand from here on, whatever breaks off
        std::erase_if(legs, [](const Leg& l) { return l.way == Way::Back; });
        for (Leg& l : legs) l.way = Way::Keep;
        return legs.empty() || Save();
    }
    void End() {   // what cannot be done now is done by the next run: the journal stays
        if (!Keep()) return;
        bool all = true;
        for (const Leg& l : legs) {
            const fs::path kept = Kept(l), slot = root / l.slot; bool lent = true;
            if (l.older) for (const fs::path& r : FilesBelow(kept)) lent = (f.Exists(slot / r) || f.Move(kept / r, slot / r)) && lent;
            if (!lent) all = false;
            else if (l.older) f.Remove(kept);
            else if (f.Exists(kept)) { f.Remove(slot); all = f.Move(kept, slot) && all; }
            if (!l.dir.empty() && l.dir != l.slot) f.Remove(root / l.dir);
            Tidy(root / l.base, l.out);
        }
        if (all) Close();
    }
    fs::path Journal() const { return root / install_root::kMovingJsonA; }
    // an exchange that waits has one of these parts, or one of these files (Keys): for whom it waits
    Users Waits(const std::set<std::string>& what) {
        rest.clear(); Read(rest); std::set<int> turns;
        for (const Leg& l : rest) { const std::set<std::string> its = Touched({ l }); if (std::any_of(what.begin(), what.end(), [&](const std::string& x) { return its.count(x) > 0; })) turns.insert(l.turn); }
        if (turns.empty()) return {};
        Mover m{ root, f, mark }; for (const Leg& l : rest) if (turns.count(l.turn)) m.legs.push_back(l);
        Users u = m.Holders(); if (!u) u.unsaid = kNotEnded; return u;
    }

private:
    static std::set<std::string> Touched(const std::vector<Leg>& legs) {   // their parts and every file they move
        std::set<std::string> r; for (const Leg& l : legs) { r.insert(l.id); for (const NewFile& n : l.in) r.insert(Key(l.base / n.rel)); for (const fs::path& o : l.out) r.insert(Key(l.base / o)); }
        return r;
    }
    static int First(const std::vector<Leg>& of) { int t = of.empty() ? 0 : of[0].turn; for (const Leg& l : of) t = (std::min)(t, l.turn); return t; }
    void Take(int turn) { rest.clear(); for (const Leg& l : legs) if (l.turn != turn) rest.push_back(l); std::erase_if(legs, [&](const Leg& l) { return l.turn != turn; }); }
    bool Beside() {   // another exchange waits, and it has no part and no file of this one: this one is the next
        rest.clear(); if (!Read(rest) || rest.empty()) return false;
        for (Leg& l : legs) l.turn = Next();
        const std::set<std::string> theirs = Touched(rest), mine = Touched(legs); return std::none_of(mine.begin(), mine.end(), [&](const std::string& x) { return theirs.count(x) > 0; });
    }
    void Close() { if (rest.empty()) { f.RemoveFile(Journal()); return; } std::vector<Leg> done; done.swap(legs); Save(); done.swap(legs); }   // this one is over
    static bool Goes(const Leg& l) { return l.way == Way::In || l.way == Way::Try; }
    using Olds = std::set<std::string>;
    Went Not(const std::string& reason, Went w) { if (why.empty()) why = reason; return w; }
    Went Unkept(const std::string& reason, Went w) { unkept = true; return Not(reason, w); }
    std::vector<std::string> Ids() const { std::vector<std::string> r; for (const Leg& l : legs) r.push_back(l.id); return r; }
    fs::path Kept(const Leg& l) const { return root / (l.slot + ".new"); }
    fs::path Gone(const Leg& l, const fs::path& rel) const { const auto y = l.yours.find(Key(rel)); return y == l.yours.end() ? Kept(l) / rel : root / l.base / y->second; }   // where an old file goes
    fs::path From(const Leg& l, const NewFile& n) const { return root / (n.from.empty() ? stored::Path(l.dir) / n.rel : n.from); }
    static Olds OldsOf(const Leg& l) { Olds o; for (const fs::path& r : l.out) o.insert(Key(r)); return o; }
    Users Holders(std::optional<Way> way = {}) const {   // the folders that hold the parts, and every file that lies where one goes or comes
        std::set<fs::path> at; const auto moves = [&](const Leg& l) { return way ? l.way == *way : l.way != Way::Keep; };
        for (const Leg& l : legs) if (moves(l)) {
            const auto file = [&](const fs::path& rel) { if (const fs::path p = root / l.base / rel; f.Exists(p)) at.insert(p); };
            for (const std::string& a : l.asks) at.insert(root / a);
            for (const fs::path& r : l.out) file(r);
            for (const NewFile& n : l.in) file(n.rel);
        }
        return at.empty() ? Users{} : f.Holders({ at.begin(), at.end() });
    }
    bool InPlace(const Leg& l, const Olds& olds, const NewFile& n) const {   // what lies there is the new file: the old one has left
        return f.Exists(root / l.base / n.rel) && (!olds.count(Key(n.rel)) || f.Exists(Gone(l, n.rel)));
    }
    bool Shift(const fs::path& a, const fs::path& b, const fs::path& rel) { if (f.Move(a, b)) return true; stuck = Slashed(rel); return false; }
    bool Forward(const Leg& l) {
        const fs::path base = root / l.base;
        for (const fs::path& r : l.out) if (!f.Exists(Gone(l, r)) && !Shift(base / r, Gone(l, r), r)) return false;
        for (const NewFile& n : l.in) if (!f.Exists(base / n.rel) && !Shift(From(l, n), base / n.rel, n.rel)) return false;
        return true;
    }
    bool Whole(const Leg& l) {
        const Olds olds = OldsOf(l);
        for (const NewFile& n : l.in) if (!EqI(f.Hash(InPlace(l, olds, n) ? root / l.base / n.rel : From(l, n)), n.sha256)) { stuck = Slashed(n.rel); return false; }
        return true;
    }
    bool Return() {   // every leg on its way back; done twice it changes nothing
        bool all = true;
        for (const Leg& l : legs) if (l.way == Way::Back) {
            const Olds olds = OldsOf(l); const fs::path base = root / l.base; std::vector<fs::path> rels = l.out; bool whole = true;
            for (const NewFile& n : l.in) { rels.push_back(n.rel); if (InPlace(l, olds, n) && !f.Move(base / n.rel, From(l, n))) whole = f.RemoveFile(base / n.rel) && whole; }
            for (const fs::path& r : l.out) if (f.Exists(Gone(l, r))) whole = Shift(Gone(l, r), base / r, r) && whole;
            if (whole) f.Remove(Kept(l)); else Not("cannot move back " + stuck, Went::Held);   // (its empty folders)
            Tidy(base, rels); all = all && whole;
        }
        return all;
    }
    void Say(Way way, std::optional<bool> trying) {
        std::vector<std::string> ids; for (const Leg& l : legs) if (l.way == way) ids.push_back(l.id);
        if (!ids.empty()) mark(ids, false, trying);
    }
    void Drop() { mark(Ids(), false, {}); Close(); }   // all is as it was
    static void Tidy(const fs::path& base, const std::vector<fs::path>& rels) {   // the folders they left empty
        std::error_code e;
        for (const fs::path& r : rels) for (fs::path d = r.parent_path(); !d.empty() && fs::remove(base / d, e); d = d.parent_path()) {}
    }
    bool Save() {
        const auto text = [](const std::string& s) { return "\"" + JsonEscape(s) + "\""; };
        const auto list = [&](const auto& v, auto one) { std::string t = "["; for (const auto& x : v) t += (t.size() > 1 ? ", " : "") + one(x); return t + "]"; };
        const auto path = [&](const fs::path& p) { return text(Slashed(p)); };
        const auto leg = [&](const Leg& l) {
            return "\n  {\"id\": " + text(l.id) + ", \"version\": " + text(l.version) + ", \"way\": " + text(kWays[int(l.way)]) + (l.older ? ", \"older\": true" : "") + (l.turn ? ", \"turn\": " + std::to_string(l.turn) : "") + ", \"base\": " + text(l.base) + ", \"slot\": " + text(l.slot) + ", \"dir\": " + text(l.dir) +
                   ", \"asks\": " + list(l.asks, text) + ", \"out\": " + list(l.out, path) + ", \"drop\": " + list(l.drop, path) +
                   ", \"yours\": " + list(l.yours, [&](const auto& y) { return "{\"rel\": " + text(y.first) + ", \"to\": " + path(y.second) + "}"; }) + ", \"in\": " +
                   list(l.in, [&](const NewFile& n) { return "{\"rel\": " + path(n.rel) + ", \"sha256\": " + text(n.sha256) + (n.from.empty() ? "" : ", \"from\": " + path(n.from)) + "}"; }) + "}"; };
        std::vector<Leg> all = rest; all.insert(all.end(), legs.begin(), legs.end());
        return f.Write(Journal(), "{\"legs\": " + list(all, leg) + "}\n");
    }
};
} }  // namespace pm::update
