// logic/components/files.h: a catalogue row's pinned files, from the generated pin data to their places. Pure apart from what the host
// injects (update::Fs, Fetch). The one archive executor of every host and every row.
//   Resolve  the ONE pin parser: a row's pinned files from {"<id>": {url, sha256, signer, "files": [{rel, url | from | copy | text, sha256, size}]}} (rels
//            install-root relative; <id>@<arch> first, a processor's own files; text = the file's words; url + sha256 of the row = one archive, from = the member of it that is the file), by the row's source: a
//            release row is refused (it comes through the update loop's verified release.json), a row with no pin source is refused.
//   SafePin  a file's rel lies strictly below the row's bound (its folder, or the folder of the release row it overrides) by path parts. A rel
//            or a member that is absolute, names a drive, holds "\\", "." or "..", or a pin without its SHA-256 is refused.
//   Open     one archive: fetched, checked by its SHA-256, its members (or all of it) unpacked. Bring's, and the installed copy's own download (bundle.h).
//   Bring    fetches each file (an archive once, its members unpacked together) into <root>/<kTemp>, checks it there (SHA-256, and for a
//            program file of a row with a signer its signature), and renames them to their places only when every one is whole.
#pragma once
#include "components.h"
#include "release_list.h"
#include <functional>
#include <set>
#include <span>

namespace pm { namespace components {
// archive = the SHA-256 of the archive at url that holds the file as from ("" = url is the file itself);
// copy = the file another row put there, beside which this one belongs (its pin is whatever that file is); text = what the file says (no download)
struct Pinned { std::string rel, url, sha256; uint64_t size = 0; std::string from, archive, signer, copy, text; };
struct Fetch {
    virtual bool Get(const Pinned& p, const fs::path& to) = 0;   // p.url's bytes in the file to
    virtual bool Unpack(const fs::path&, const std::vector<std::string>&, const fs::path&) { return false; }   // these members of an archive, with their paths, into a folder
    virtual bool Signed(const fs::path&, const std::string&) { return false; }   // the program file is validly signed by this name
    Rsa rsa;   // how this system checks a signature (none = no signed list is read)
    virtual ~Fetch() = default;
};
// a host's file system in std's words; what a file's hash is, is the host's
struct DiskFs : update::Fs {
    bool Move(const fs::path& a, const fs::path& b) override { std::error_code e; fs::rename(a, b, e); return !e; }
    bool Exists(const fs::path& p) override { std::error_code e; return fs::exists(p, e); }
    void Remove(const fs::path& p) override { std::error_code e; fs::remove_all(p, e); }
    bool RemoveFile(const fs::path& p) override { std::error_code e; return !fs::is_directory(p, e) && (fs::remove(p, e), !e); }
};
// where the rels lie: below root, or (strip > 0) below a folder that stands for a release row's, its name cut off: a runtime being built
struct Place { fs::path root; size_t strip = 0; fs::path of(const std::string& rel) const { return root / rel.substr(strip); } };
inline constexpr const char* kTemp = "download/parts";

// rel strictly below folder, by path parts ("a/b2/x" is not below "a/b")
inline bool Below(const fs::path& rel, const fs::path& folder) {
    auto r = rel.begin();
    for (const auto& f : folder) { if (r == rel.end() || *r != f) return false; ++r; }
    return !folder.empty() && r != rel.end();
}
// a relative path of plain parts (a member's too: the unpacker gets it as an argument)
inline bool PlainRel(std::string_view s) {
    const fs::path r{ std::string(s) };
    if (s.empty() || s.front() == '-' || s.front() == '@' || s.find_first_of(":\\") != s.npos || !r.has_filename() || r.has_root_directory()) return false;
    return std::none_of(r.begin(), r.end(), [](const fs::path& c) { return c == ".." || c == "."; });
}
inline bool SafePin(const Pinned& p, const fs::path& bound) {
    return PlainRel(p.rel) && (p.copy.empty() ? !p.sha256.empty() : PlainRel(p.copy)) && Below(fs::path(p.rel), bound) && (p.from.empty() || PlainRel(p.from));
}
// the row's bound: its folder, or the folder of the release row it overrides
inline std::string Bound(std::span<const Item> cat, const Item& it) {
    if (!*it.overrides) return it.folder;
    for (const Item& o : cat) if (std::string_view(o.id) == it.overrides) return o.folder;
    return "";
}
// the row's pin data on this processor; null = none
inline const JValue* PinRow(const Item& it, const JValue& pins, const std::string& arch) {
    const JValue* own = arch.empty() ? nullptr : pins.get((std::string(it.id) + "@" + arch).c_str());
    return own ? own : pins.get(it.id);
}
// "" = resolved into out, else why not. list: kFiles = the row's own; kRestore = an override row's paths as the owner's package has them (the
// archive that holds them is named by the signed list: bundle.h OwnPackage)
inline constexpr const char* kFiles = "files", * kRestore = "restore";
inline std::string Resolve(std::span<const Item> cat, const Item& it, const JValue& pins, std::vector<Pinned>& out, const std::string& arch = "", const char* list = kFiles) {
    const std::string_view src(it.source);
    if (IsScript(it)) return "";
    if (src == "release") return "release rows come through the update loop";
    if (src.rfind("pin:", 0) != 0) return std::string(it.id) + " has no pin source";
    const JValue* row = PinRow(it, pins, arch);
    const JValue* fl = row ? row->get(list) : nullptr;
    if (!fl || fl->type != JValue::Array) return std::string("no pinned files for ") + it.id;
    const std::string bound = Bound(cat, it);
    for (const JValue& f : fl->a) {
        const JValue* n = f.get("size");
        Pinned p{ f.str("rel"), f.str("url"), f.str("sha256"), n ? uint64_t(n->n) : 0, f.str("from"), "", "", f.str("copy"), f.str("text") };
        if (!p.from.empty()) { p.url = row->str("url"); p.archive = row->str("sha256"); }
        const std::string ext = fs::path(p.rel).extension().string();
        if (ext == ".dll" || ext == ".exe") p.signer = row->str("signer");
        if (!SafePin(p, bound) || (!p.from.empty() && p.archive.empty() && std::string_view(list) == kFiles)) return "a pinned file outside its folder or without its sha256: " + p.rel + (p.from.empty() ? "" : " from " + p.from);
        out.push_back(std::move(p));
    }
    return "";
}
// "" = these members (none named: all) of the archive at url are in out, a folder below tmp, else why not; a whole archive left in tmp serves again
inline std::string Open(const fs::path& tmp, const std::string& url, const std::string& sha256, const std::vector<std::string>& members, update::Fs& fsys, Fetch& fetch, fs::path& out) {
    const fs::path arc = tmp / (sha256 + ".archive");
    const auto whole = [&] { return update::EqI(fsys.Hash(arc), sha256); };
    std::error_code e; out = tmp / sha256; fs::create_directories(out, e);
    Pinned p; p.url = url; p.sha256 = sha256;
    if (!whole() && !fetch.Get(p, arc)) return "its archive could not be fetched";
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
// "" = every file is in its place, else why not, in words about the part (the file is told to say: "bad"; then none was changed, unless the move itself failed). tmp: where
// the bytes land, the caller's to remove (an archive left there by an earlier row serves again); say: "keep" | "fetch" per file, before the first is fetched, then "got" per fetched one, "bad" for the one that stopped it. A runtime
// being built takes what is whole in the installed one (root): no second download. takeOut: every file is brought anew, and this runs once all of
// them are whole, before the first takes its place ("" = go on): what is there goes only when what takes its place is here
inline std::string Bring(const fs::path& root, const fs::path& tmp, const Place& to, std::vector<Pinned>& all, update::Fs& fsys, Fetch& fetch, const std::function<void(const char*, const std::string&)>& say, const std::function<std::string()>& takeOut = {}) {
    std::error_code e;
    const auto is = [&](const fs::path& f, const std::string& sha) { return update::EqI(fsys.Hash(f), sha); };
    for (Pinned& p : all) if (!p.copy.empty()) {   // its pin is what that file is now
        if ((p.sha256 = fsys.Hash(to.of(p.copy))).empty()) { say("bad", p.rel); return "a file of it is a copy of another part's, which is not there"; }
        p.size = fs::file_size(to.of(p.copy), e);
    }
    std::vector<Pinned> files = all;
    std::erase_if(files, [&](const Pinned& p) { const bool whole = !takeOut && is(to.of(p.rel), p.sha256); say(whole ? "keep" : "fetch", p.rel); return whole; });
    if (!files.empty()) fs::create_directories(tmp, e);
    std::vector<fs::path> got; std::set<std::string> open;
    const auto bad = [&](const Pinned& p, const std::string& why) { say("bad", p.rel); return why; };
    const std::string load = "could not be downloaded";
    for (const Pinned& p : files) {
        fs::path at = tmp / ("f" + std::to_string(got.size()));
        const fs::path twin = !p.copy.empty() ? to.of(p.copy) : to.strip ? root / p.rel : fs::path();
        if (!twin.empty() && is(twin, p.sha256)) fs::copy_file(twin, at, fs::copy_options::overwrite_existing, e);
        else if (!p.text.empty()) std::ofstream(at, std::ios::binary) << p.text;
        else if (p.archive.empty()) { if (!fetch.Get(p, at)) return bad(p, load); }
        else {
            if (open.insert(p.archive).second) {
                std::vector<std::string> members; for (const Pinned& m : files) if (m.archive == p.archive) members.push_back(m.from);
                fs::path out;
                if (const std::string why = Open(tmp, p.url, p.archive, members, fsys, fetch, out); !why.empty()) return bad(p, load + ": " + why);
            }
            at = MemberAt(tmp / p.archive, p.from);
        }
        if (!is(at, p.sha256)) return bad(p, load + ": not the expected file");
        if (!p.signer.empty() && !fetch.Signed(at, p.signer)) return bad(p, "a file of it is not validly signed by " + p.signer);
        got.push_back(at); say("got", p.rel);
    }
    if (takeOut) if (const std::string why = takeOut(); !why.empty()) return why;
    for (size_t i = 0; i < files.size(); i++) {
        const fs::path dst = to.of(files[i].rel);
        fs::create_directories(dst.parent_path(), e); fs::rename(got[i], dst, e);
        if (e) return bad(files[i], "a file of it could not be put in its place");
    }
    return "";
}
} }  // namespace pm::components
