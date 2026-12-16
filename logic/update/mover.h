// logic/update/mover.h: the ONE mover of installed files, for the update loop's units (update.h Apply) and the component engine's rows (operations.h).
// It exchanges any list of files of any number of parts: all of them or none, whatever breaks off. Pure: std only; the disk is the host's (Fs).
//   Leg      one part in the exchange: new files (rel, hash, where each was staged) and the old ones that go (rel), below `base`. The old ones go to
//            `slot`, with their paths, one version deep. asks = the folders whose loaded modules hold the part.
//   Leaves   (the one rule of what goes, for units and rows; Setup's Remove-PartFiles is its twin): the files the installed part's own list names, and a file that lies exactly
//            where a new one goes. Anything else below `base` is the user's: not moved, hashed or deleted, and its folder stays. A file in the way that no list names, and a
//            listed text a person changed, is theirs too: it goes beside its place as <name>.yours and stays for good; only a way back puts it in its place again.
//            So `slot` never holds a file of the user's, and the older slot can go.
//   Journal  <root>/<kMovingJson>: the legs, written whole before the first move, gone after the last thing is done. While it is there no other exchange begins.
//   Marks    two words in the parts' record (Marker, the host's): `moving` from before the first move until after the last: a loader does not load such a
//            part, and starts the updater. Then `trying`: the new files, not proven yet. A loader asks before it loads and once more when it has the module,
//            and the mover asks who holds the files after the mark stands: so either sees the other, whichever comes first.
//   Go       in: every old file base -> slot.new, then every new one from its staged place -> base. A move that fails turns all legs back.
//   Back     the new files go to where they were staged, then the old ones take their places. Also after a check that failed (update.h).
//   End      slot.new takes slot's name (only now does the older version go), then the journal goes.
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
struct Fs {
    virtual bool Move(const fs::path& from, const fs::path& to) = 0;   // a file or a folder, to a name that is free; its folder is made where it is missing
    virtual bool Exists(const fs::path& p) = 0;   // a file or a folder
    virtual void Remove(const fs::path& p) = 0;
    virtual bool RemoveFile(const fs::path&) { return false; }   // one file, never a folder; missing = removed; false = not removed
    virtual std::string Hash(const fs::path& file) = 0;   // SHA-256 hex in the updater; "" = no such file
    virtual std::string Holders(const fs::path&) { return ""; }   // who holds a module in or below the folder; "" = nobody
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
enum class Way { In, Back, Keep };   // Keep: it stands, its slot is still to change its name
inline constexpr const char* kWays[] = { "in", "back", "keep" };
struct Leg { std::string id, version, base, slot, dir; std::vector<std::string> asks; std::vector<NewFile> in; std::vector<fs::path> out, drop; Way way = Way::In; std::map<std::string, fs::path> yours; };   // all paths below the root; drop: files this change makes out of date; yours: Key of an old one that is the user's -> its new name
using Marker = std::function<bool(const std::vector<std::string>& ids, bool moving, std::optional<bool> trying)>;   // all ids in one write; trying: nullopt = as it is; false = not written
struct OwnFile { fs::path rel; std::string sha256; };   // as the installed part's list names it; "" = its bytes are not compared
inline bool ByHand(const fs::path& rel) {   // the kinds of file a person edits: a program that differs is a damaged one
    const std::string e = Key(rel.extension());
    for (const char* x : { ".conf", ".cfg", ".ini", ".json", ".lua", ".txt", ".vpy" }) if (e == x) return true;
    return false;
}
// l.in stands; all: the whole old list goes (a unit), else only what lies in the way (a row: its other files stay as they are)
inline void Leaves(Leg& l, const fs::path& root, const std::vector<OwnFile>& had, bool all, Fs& f) {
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
    for (const auto& [key, o] : list) if (all || in.count(key)) leave(o->rel, o);
    for (const NewFile& n : l.in) if (!list.count(Key(n.rel))) leave(n.rel, nullptr);
}
enum class Went { Done, Held, Back };   // Held: not now (why), the journal says whether something is left to do; Back: all as it was (why)

struct Mover {
    fs::path root; Fs& f; Marker mark; std::vector<Leg> legs; std::string why, who, stuck;   // who: holds files of it; stuck: the file that could not be moved

    // what an earlier run left behind; false = nothing
    bool Open() {
        std::ifstream in(Journal(), std::ios::binary); if (!in) return false;
        std::stringstream text; text << in.rdbuf(); JValue v; std::string err;
        const JValue* list = JsonParse(text.str(), v, err) ? v.get("legs") : nullptr;
        for (const JValue& x : list ? list->a : std::vector<JValue>{}) {
            Leg l{ x.str("id"), x.str("version"), x.str("base"), x.str("slot"), x.str("dir") };
            for (int w = 0; w < int(std::size(kWays)); w++) if (x.str("way") == kWays[w]) l.way = Way(w);
            const auto each = [&](const char* key, auto take) { if (const JValue* a = x.get(key)) for (const JValue& n : a->a) take(n); };
            each("asks", [&](const JValue& n) { l.asks.push_back(n.s); });
            each("in", [&](const JValue& n) { l.in.push_back({ stored::Path(n.str("rel")), n.str("sha256"), stored::Path(n.str("from")) }); });
            each("out", [&](const JValue& n) { l.out.push_back(stored::Path(n.s)); });
            each("drop", [&](const JValue& n) { l.drop.push_back(stored::Path(n.s)); });
            each("yours", [&](const JValue& n) { l.yours[Key(stored::Path(n.str("rel")))] = stored::Path(n.str("to")); });
            legs.push_back(std::move(l));
        }
        return true;
    }
    // the exchange; resumed: the legs are the journal's
    Went Go(bool resumed) {
        if (!resumed) {
            for (const Leg& l : legs) if (f.Remove(Kept(l)); f.Exists(Kept(l))) return Not("an older exchange's files could not be removed", Went::Back);
            if (!Save()) return Not("the list of its files could not be written", Went::Back);
        }
        if (!mark(Ids(), true, {})) { if (!resumed) Drop(); return Not("the record could not be written", resumed ? Went::Held : Went::Back); }
        if (who = Holders(); !who.empty()) { if (!resumed) Drop(); return Not("in use by " + who, Went::Held); }
        bool go = true;
        if (resumed) for (const Leg& l : legs) go = go && (l.way != Way::In || Whole(l));   // all or none, so asked of all before the first move
        for (const Leg& l : legs) go = go && (l.way != Way::In || Forward(l));
        if (!go) { for (Leg& l : legs) if (l.way == Way::In) l.way = Way::Back; Save(); }
        if (!Return()) return Went::Held;
        if (!go) { Drop(); return Not("cannot move", Went::Back); }
        for (const Leg& l : legs) if (l.way == Way::In) for (const fs::path& d : l.drop) f.RemoveFile(root / d);
        Say(Way::Back, false); Say(Way::Keep, {}); Say(Way::In, true);
        return Went::Done;
    }
    // these parts go back to what was there (a check failed); Held: somebody opened the new ones meanwhile, the next run does it
    Went Back(const std::vector<std::string>& ids) {
        for (Leg& l : legs) if (std::find(ids.begin(), ids.end(), l.id) != ids.end()) l.way = Way::Back;
        Save();
        if (!mark(ids, true, {})) return Not("the record could not be written", Went::Held);
        if (who = Holders(Way::Back); !who.empty()) return Not("in use by " + who, Went::Held);
        if (!Return()) return Went::Held;
        return mark(ids, false, false) ? Went::Done : Not("the record could not be written", Went::Held);
    }
    void End() {   // what cannot be done now is done by the next run: the journal stays
        std::erase_if(legs, [](const Leg& l) { return l.way == Way::Back; });
        for (Leg& l : legs) l.way = Way::Keep;
        if (!legs.empty() && !Save()) return;
        bool all = true;
        for (const Leg& l : legs) {
            if (f.Exists(Kept(l))) { f.Remove(root / l.slot); all = f.Move(Kept(l), root / l.slot) && all; }
            if (!l.dir.empty() && l.dir != l.slot) f.Remove(root / l.dir);
            Tidy(root / l.base, l.out);
        }
        if (all) f.RemoveFile(Journal());
    }
    fs::path Journal() const { return root / install_root::kMovingJsonA; }

private:
    using Olds = std::set<std::string>;
    Went Not(const std::string& reason, Went w) { if (why.empty()) why = reason; return w; }
    std::vector<std::string> Ids() const { std::vector<std::string> r; for (const Leg& l : legs) r.push_back(l.id); return r; }
    fs::path Kept(const Leg& l) const { return root / (l.slot + ".new"); }
    fs::path Gone(const Leg& l, const fs::path& rel) const { const auto y = l.yours.find(Key(rel)); return y == l.yours.end() ? Kept(l) / rel : root / l.base / y->second; }   // where an old file goes
    fs::path From(const Leg& l, const NewFile& n) const { return root / (n.from.empty() ? stored::Path(l.dir) / n.rel : n.from); }
    static Olds OldsOf(const Leg& l) { Olds o; for (const fs::path& r : l.out) o.insert(Key(r)); return o; }
    std::string Holders(std::optional<Way> way = {}) const {
        std::set<std::string> asked; std::string by;
        for (const Leg& l : legs) if (way ? l.way == *way : l.way != Way::Keep) for (const std::string& a : l.asks) if (by.empty() && asked.insert(a).second) by = f.Holders(root / a);
        return by;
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
    void Drop() { mark(Ids(), false, {}); f.RemoveFile(Journal()); }   // all is as it was
    static void Tidy(const fs::path& base, const std::vector<fs::path>& rels) {   // the folders they left empty
        std::error_code e;
        for (const fs::path& r : rels) for (fs::path d = r.parent_path(); !d.empty() && fs::remove(base / d, e); d = d.parent_path()) {}
    }
    bool Save() {
        const auto text = [](const std::string& s) { return "\"" + JsonEscape(s) + "\""; };
        const auto list = [&](const auto& v, auto one) { std::string t = "["; for (const auto& x : v) t += (t.size() > 1 ? ", " : "") + one(x); return t + "]"; };
        const auto path = [&](const fs::path& p) { return text(Slashed(p)); };
        const auto leg = [&](const Leg& l) {
            return "\n  {\"id\": " + text(l.id) + ", \"version\": " + text(l.version) + ", \"way\": " + text(kWays[int(l.way)]) + ", \"base\": " + text(l.base) + ", \"slot\": " + text(l.slot) + ", \"dir\": " + text(l.dir) +
                   ", \"asks\": " + list(l.asks, text) + ", \"out\": " + list(l.out, path) + ", \"drop\": " + list(l.drop, path) +
                   ", \"yours\": " + list(l.yours, [&](const auto& y) { return "{\"rel\": " + text(y.first) + ", \"to\": " + path(y.second) + "}"; }) + ", \"in\": " +
                   list(l.in, [&](const NewFile& n) { return "{\"rel\": " + path(n.rel) + ", \"sha256\": " + text(n.sha256) + (n.from.empty() ? "" : ", \"from\": " + path(n.from)) + "}"; }) + "}"; };
        return f.Write(Journal(), "{\"legs\": " + list(legs, leg) + "}\n");
    }
};
} }  // namespace pm::update
