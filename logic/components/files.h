// logic/components/files.h: a catalogue row's pinned files, from the generated pin data to their places. Pure apart from what the host
// injects (update::Fs, Fetch). The one archive executor of every host and every row.
//   Resolve  the ONE pin parser: a row's pinned files from {"<id>": {url, sha256, signer, "files": [{rel, url | from | copy | text, sha256, size, load, also}]}} (rels
//            install-root relative; also = [{url, from, sha256, load}]: the same file elsewhere, sha256 = the archive's where there is a from, load = the
//            bytes it costs there (none said: size); archive = the SHA-256 of the file's own archive at url; "hosts" at the top: fetch.h; <id>@<arch> first, a processor's own files; text = the file's words; url + sha256 of the row = one archive, from = the member of it that is the file), by the row's source: a
//            release row is refused (it comes through the update loop's verified release.json), a row with no pin source is refused.
//   SafePin  a file's rel lies strictly below the row's folder by path parts. A rel
//            or a member that is absolute, names a drive, holds "\\", "." or "..", or a pin without its SHA-256 is refused.
//   Open     one whole archive: fetched, checked by its SHA-256, its members (or all of it) unpacked. The installed copy's own download (bundle.h), and
//            Bring's where the server gives no parts.
//   Bring    asks for room, then fetches each file into <root>/<kTemp>, from the address that costs least, then the next: its hash judges, never the
//            address. Of an archive only the members, where the server lets us (fetch.h Ranges). It checks each as soon as it is whole (SHA-256, and for
//            a program file of a row with a signer its signature). It puts nothing in its place: that is the one mover's
//            (logic/update/mover.h).
#pragma once
#include "fetch.h"
#include <span>
#include <utility>

namespace pm { namespace components {
// a host's file system in std's words; what a file's hash is, is the host's
struct DiskFs : update::Fs {
    bool Move(const fs::path& a, const fs::path& b) override { std::error_code e; fs::create_directories(b.parent_path(), e); fs::rename(a, b, e); return !e; }
    bool Exists(const fs::path& p) override { std::error_code e; return fs::exists(p, e); }
    void Remove(const fs::path& p) override { std::error_code e; fs::remove_all(p, e); }
    bool RemoveFile(const fs::path& p) override { std::error_code e; return !fs::is_directory(p, e) && (fs::remove(p, e), !e); }
};
// where the rels lie: below root, or (strip > 0) below a folder that stands for a release row's, its name cut off: a runtime being built
struct Place { fs::path root; size_t strip = 0; fs::path of(const std::string& rel) const { return root / rel.substr(strip); } };
inline constexpr const char* kTemp = "download/parts", * kSecond = "beside";   // kSecond: below it, for a run beside an exchange that waits, whose new files still lie there;

inline bool SafePin(const Pinned& p, const fs::path& bound) {
    for (const Address& a : p.also) if (a.url.empty() || (!a.from.empty() && (a.archive.empty() || !PlainRel(a.from)))) return false;
    return PlainRel(p.rel) && (p.copy.empty() ? !p.sha256.empty() : PlainRel(p.copy)) && Below(fs::path(p.rel), bound) && (p.from.empty() || PlainRel(p.from));
}
// the key of the row's pin data on this processor; "" = none
inline std::string PinKey(const Item& it, const JValue& pins, const std::string& arch) {
    const auto of = ListArg(it.arch, '|');   // a row for other processors only: its own files, as its package asks for them
    const std::string own = std::string(it.id) + "@" + (of.empty() || OnArch(it, arch) && !arch.empty() ? arch : std::string(of[0]));
    return pins.get(own.c_str()) ? own : pins.get(it.id) ? it.id : "";
}
inline const JValue* PinRow(const Item& it, const JValue& pins, const std::string& arch) { const std::string k = PinKey(it, pins, arch); return k.empty() ? nullptr : pins.get(k.c_str()); }   // null = none
inline constexpr const char* kFiles = "files";   // the key of a pin row's list
inline bool OnList(const Item& it) { return std::string_view(it.source).starts_with("pin:"); }   // its files stand on the list of parts; else a release, a script or the PC's system (system:) brings them, and no list names them
inline std::string NotListed(const Item& it) { return std::string("no pinned files for ") + it.id + ": PushMPC's list of parts does not name it. Run Setup to repair PushMPC"; }   // a list older than the program
// "" = resolved into out, else why not
inline std::string Resolve(const Item& it, const JValue& pins, std::vector<Pinned>& out, const std::string& arch = "") {
    const std::string_view src(it.source);
    if (IsScript(it)) return "";
    if (src == "release") return "release rows come through the update loop";
    if (!OnList(it)) return std::string(it.id) + " has no pin source";
    const JValue* row = PinRow(it, pins, arch);
    const JValue* fl = row ? row->get(kFiles) : nullptr;
    if (!row) return NotListed(it);
    if (!fl || fl->type != JValue::Array) return std::string("no pinned files for ") + it.id;
    for (const JValue& f : fl->a) {
        const JValue* n = f.get("size");
        Pinned p{ f.str("rel"), f.str("url"), f.str("sha256"), n ? uint64_t(n->n) : 0, f.str("from"), "", "", f.str("copy"), f.str("text") };
        if (!p.from.empty() && (p.archive = f.str("archive")).empty()) { p.url = row->str("url"); p.archive = row->str("sha256"); }
        const auto load = [](const JValue& v) { const JValue* l = v.get("load"); return l ? uint64_t(l->n) : 0; };
        p.load = load(f);
        if (const JValue* also = f.get("also")) for (const JValue& a : also->a) p.also.push_back({ a.str("url"), a.str("from"), a.str("from").empty() ? "" : a.str("sha256"), load(a) });
        if (const JValue* hosts = pins.get("hosts")) for (const JValue& h : hosts->a) p.hosts.push_back(h.s);
        const std::string ext = fs::path(p.rel).extension().string();
        if (ext == ".dll" || ext == ".exe") p.signer = row->str("signer");
        if (!SafePin(p, it.folder) || (!p.from.empty() && p.archive.empty())) return "a pinned file outside its folder or without its sha256: " + p.rel + (p.from.empty() ? "" : " from " + p.from);
        out.push_back(std::move(p));
    }
    return "";
}
inline std::string Upper(std::string s) { for (char& c : s) if (c >= 'a' && c <= 'z') c = char(c - 'a' + 'A'); return s; }
inline bool Loaded(Fetch& fetch, const Pinned& p, const fs::path& to) {   // the whole of it, counted once it is here
    if (!fetch.Get(p, to)) return false;
    std::error_code e; const uint64_t n = fs::file_size(to, e); fetch.Came(e ? 0 : n);
    return true;
}
// "" = these members (none named: all) of the archive at url are in out, a folder below tmp, else why not; a whole archive left in tmp serves again
inline std::string Open(const fs::path& tmp, const std::string& url, const std::string& sha256, const std::vector<std::string>& members, update::Fs& fsys, Fetch& fetch, fs::path& out) {
    const fs::path arc = tmp / (sha256 + ".archive");
    const auto whole = [&] { return update::EqI(fsys.Hash(arc), sha256); };
    std::error_code e; out = tmp / sha256; fs::create_directories(out, e);
    Pinned p; p.url = url; p.sha256 = sha256;
    if (!whole() && !Loaded(fetch, p, arc)) return "its archive could not be fetched";
    if (!whole()) return "its archive is not the expected one";
    return fetch.Unpack(arc, members, out) ? "" : "its archive could not be unpacked";
}
// where a member lies in the unpacked folder; "*<path>" (tar's pattern) = the one file whose path ends so: a package that keeps its files below a folder of its own name
inline fs::path MemberAt(const fs::path& dir, const std::string& from) {
    if (from.front() != '*') return dir / from;
    std::vector<fs::path> found; std::error_code e;
    const std::string end = "/" + from.substr(1);
    for (fs::recursive_directory_iterator i(dir, e), none; !e && i != none; i.increment(e)) if (const std::string p = i->path().generic_string(); i->is_regular_file(e) && p.size() >= end.size() && update::EqI(std::string_view(p).substr(p.size() - end.size()), end)) found.push_back(i->path());
    return found.size() == 1 ? found[0] : fs::path();
}
// "" = this much more fits where root is, else the sentence. What is replaced never counts as free: it stays until the new files are whole, and a kept old copy longer
inline std::string Room(fs::path root, uint64_t need) {
    constexpr uint64_t kMB = 1000000; std::error_code e;
    while (!fs::exists(root, e) && root.has_relative_path()) root = root.parent_path();
    const fs::space_info s = fs::space(root, e);
    return e || s.available >= need ? "" : "not enough free space: it needs " + std::to_string(need / kMB + 1) + " MB, " + std::to_string(s.available / kMB) + " MB are free";
}
// "" = every file is whole, in its place or staged below tmp (loose: those that are still to take their places), else why not, in words about the part
// (the file is told to say: "bad"); nothing in its place is touched. tmp is the caller's to remove (an archive left there by an earlier row serves
// again); say: "keep" | "fetch" per file, before the first is fetched, then "got" per fetched one, "bad" for the one that stopped it. A runtime being
// built takes what is whole in the installed one (root): no second download. anew: every file is brought, also one that is whole where it is
struct Loose { std::string rel, sha256; fs::path at; };
inline std::string Bring(const fs::path& root, const fs::path& tmp, const Place& to, std::vector<Pinned>& all, update::Fs& fsys, Fetch& fetch, const std::function<void(const char*, const std::string&)>& say, std::vector<Loose>& loose, bool anew = false) {
    std::error_code e;
    const auto is = [&](const fs::path& f, const std::string& sha) { return update::EqI(fsys.Hash(f), sha); };
    for (Pinned& p : all) if (!p.copy.empty()) {   // its pin is what that file is now
        if ((p.sha256 = fsys.Hash(to.of(p.copy))).empty()) { say("bad", p.rel); return "a file of it is a copy of another part's, which is not there"; }
        p.size = fs::file_size(to.of(p.copy), e);
    }
    std::vector<Pinned> files = all;
    std::erase_if(files, [&](const Pinned& p) { const bool whole = !anew && is(to.of(p.rel), p.sha256); say(whole ? "keep" : "fetch", p.rel); return whole; });
    if (!files.empty()) fs::create_directories(tmp, e);
    std::vector<fs::path> got(files.size()); std::vector<std::vector<Address>> at(files.size());   // got: where each whole one lies; at: where each may still come from, the next one last
    std::string fake;   // the right bytes, not signed as they should be: no other address helps
    const auto bad = [&](const Pinned& p, const std::string& why) { say("bad", p.rel); return why; };
    const auto fail = [&](const Pinned& p, const std::string& why) { return bad(p, !fake.empty() ? fake : "could not be downloaded" + (fetch.NoNetwork() ? ": there is no internet connection" : why.empty() ? "" : ": " + why)); };
    const auto judge = [&](size_t i, const fs::path& f) -> std::string {
        if (!is(f, files[i].sha256)) return "not the expected file";
        if (!files[i].signer.empty() && !fetch.Signed(f, files[i].signer)) return fake = "a file of it is not validly signed by " + files[i].signer;
        got[i] = f; say("got", files[i].rel); return "";
    };
    const auto room = [&](uint64_t packed) { for (size_t i = 0; i < files.size(); i++) if (got[i].empty()) packed += files[i].size; return Room(tmp, packed); };   // what is loaded, and what is made of it
    const auto own = [&](size_t i) { return tmp / ("f" + std::to_string(i)); };
    fetch.loaded = fetch.total = 0;
    for (size_t i = 0; i < files.size(); i++) {
        const Pinned& p = files[i];
        const auto held = fetch.holds.find(Upper(p.sha256));
        const fs::path twin = !p.copy.empty() ? to.of(p.copy) : held != fetch.holds.end() ? held->second.at : to.strip ? root / p.rel : fs::path();
        if (p.copy.empty() && held != fetch.holds.end() && std::exchange(held->second.staged, false) && is(twin, p.sha256)) { if (const std::string why = judge(i, twin); !why.empty()) return fail(p, why); continue; }   // once: a second file of the same bytes is a copy
        bool here = !twin.empty() && is(twin, p.sha256);
        if (here) fs::copy_file(twin, own(i), fs::copy_options::overwrite_existing, e);
        else if (p.text.empty()) here = fetch.Near(p, own(i)) && is(own(i), p.sha256);
        else std::ofstream(own(i), std::ios::binary) << p.text;
        if (here || !p.text.empty()) { if (const std::string why = judge(i, own(i)); !why.empty()) return fail(p, why); continue; }
        at[i] = p.also; if (!p.url.empty()) at[i].push_back({ p.url, p.from, p.archive, p.load });
        if (at[i].empty()) return fail(p, "no address is known");
        for (Address& a : at[i]) if (!a.load) a.load = p.size;
        std::stable_sort(at[i].begin(), at[i].end(), [](const Address& a, const Address& b) { return a.load > b.load; });
        fetch.total += at[i].back().load;
    }
    if (const std::string why = room(fetch.total); !why.empty()) return fail(files.front(), why);
    std::string why;   // of the last address that failed; a file taken along with an earlier one reads it too
    for (size_t i = 0; i < files.size(); i++) while (got[i].empty()) {
        if (at[i].empty() || !fake.empty()) return fail(files[i], why);
        const Address a = at[i].back(); std::vector<size_t> with; std::vector<Pinned> from;   // every file that is to come from this archive now
        for (size_t k = i; k < files.size(); k++) if (got[k].empty() && !at[k].empty() && (k == i || (!a.archive.empty() && at[k].back() == a))) {
            from.push_back(files[k]); Pinned& p = from.back(); p.url = a.url; p.from = at[k].back().from; p.archive = a.archive; p.load = at[k].back().load;
            with.push_back(k); at[k].pop_back();
        }
        if (a.archive.empty()) {   // a file for each address: what one left half is never continued with another's bytes
            const fs::path f = own(i).concat("-" + std::to_string(at[i].size()));
            why = Loaded(fetch, from.front(), f) ? judge(i, f) : ""; continue;
        }
        Pinned all = from.front(); all.sha256 = a.archive; const fs::path arc = tmp / (a.archive + ".archive"); fetch.Have(all, arc);
        std::vector<const Pinned*> want; for (const Pinned& p : from) want.push_back(&p);
        uint64_t length = 0;
        if (!is(arc, a.archive) && Ranges(tmp, want, fetch, [&](size_t k, const fs::path& f) { return judge(with[k], f); }, why, length) != Got::Whole) continue;
        std::vector<std::string> members; for (size_t k = 0; k < with.size(); k++) if (got[with[k]].empty()) members.push_back(from[k].from);
        fs::path out;
        if ((why = room(length)).empty()) why = Open(tmp, a.url, a.archive, members, fsys, fetch, out);
        for (size_t k = 0; k < with.size() && why.empty(); k++) if (got[with[k]].empty()) why = judge(with[k], MemberAt(out, from[k].from));
    }
    for (size_t i = 0; i < files.size(); i++) loose.push_back({ files[i].rel, files[i].sha256, got[i] });
    return "";
}
} }  // namespace pm::components
