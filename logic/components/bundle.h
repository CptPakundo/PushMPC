// logic/components/bundle.h: what the installed release itself consists of, as the source of files: the download (tarball) a copy on Linux or macOS
// came from, for its script parts, and the package a release row came from, for the files another row stands in for. A download cannot hold its
// own SHA-256, so the copy keeps two files of it (app/components/bundle.sh; Windows: in the filter component, pm_install.ps1 Invoke-Package):
// bundle.json {tag, list: the address of that release's signed list; a tarball also name, version, folder} and the release key. Pure: what
// fetches, unpacks and checks a signature is the host's. Each gives "" or a sentence why not (then nothing changed); tmp is the caller's to remove.
//   SignedList   the list of the installed release, never the newest: it must be for the same tag, so an older list, validly signed, is refused too
//   BringBundle  dir = the unpacked download
//   BringUnit    stage/<its folder> = the installed release's own package of a release row: what Setup's step for it installs from
//   OwnPackage   these members (Resolve's kRestore) get the package of the installed release row as their archive; another version's is refused
#pragma once
#include "files.h"
#include "release_list.h"

namespace pm { namespace components {
inline constexpr const char* kBundleFile = "bundle.json", * kKeyFile = "release-key.xml";

inline std::string SignedList(const fs::path& copy, const fs::path& tmp, Fetch& fetch, JValue& b, Release& rel) {
    bool known = false, key = false;
    std::string err; std::error_code e;
    const std::string text = ReadText(copy / kBundleFile, known), keyXml = ReadText(copy / kKeyFile, key);
    if (!known || !key || !JsonParse(text, b, err)) return "this copy does not say which release it came from; set it up again from a download";
    const std::string tag = b.str("tag"), list = b.str("list");
    fs::create_directories(tmp, e);
    const auto get = [&](const std::string& url, const char* to, std::string& bytes) { Pinned p; p.url = url; bool there = false; if (fetch.Get(p, tmp / to)) bytes = ReadText(tmp / to, there); return there; };
    std::string json, sig;
    if (!get(list, "release.json", json) || !get(list + ".sig", "release.json.sig", sig)) return "the list of release " + tag + " could not be fetched";
    if (const std::string why = CheckSignature(json, sig, keyXml, fetch.rsa); !why.empty()) return "the list of release " + tag + " is refused: " + why;
    if (!ParseRelease(json, rel, err)) return "the list of release " + tag + " is not valid: " + err;
    return rel.tag == tag ? "" : "the list is for release " + rel.tag + ", this copy is " + tag;
}
inline std::string BringBundle(const fs::path& copy, const fs::path& tmp, update::Fs& fsys, Fetch& fetch, fs::path& dir) {
    JValue b; Release rel;
    if (const std::string why = SignedList(copy, tmp, fetch, b, rel); !why.empty()) return why;
    const std::string name = b.str("name"), version = b.str("version");
    for (const ReleaseComponent& d : rel.downloads) {
        if (d.name != name || d.version != version) continue;
        const std::string why = Open(tmp, ResolveUrl(b.str("list"), rel, d.url), d.sha256, {}, fsys, fetch, dir);
        dir /= b.str("folder");
        return why.empty() ? "" : name + " " + version + ": " + why;
    }
    return "release " + rel.tag + " lists no " + name + " " + version;
}
inline fs::path CopyAt(const fs::path& root, std::span<const Item> cat) {   // the folder that keeps the two files: a tarball's copy itself, or the release row's that has them
    for (const Item& o : cat) if (*o.folder && fs::exists(root / o.folder / kBundleFile)) return root / o.folder;
    return root;
}
inline std::string BringUnit(const fs::path& root, std::span<const Item> cat, const Item& it, const fs::path& tmp, update::Fs& fsys, Fetch& fetch, fs::path& stage) {
    JValue b; Release rel; fs::path at; std::error_code e;
    if (const std::string why = SignedList(CopyAt(root, cat), tmp, fetch, b, rel); !why.empty()) return why;
    const ReleaseComponent* c = rel.find(it.id, "");
    if (!c) return "release " + rel.tag + " has no such package";
    if (const std::string why = Open(tmp, ResolveUrl(b.str("list"), rel, c->url), c->sha256, {}, fsys, fetch, at); !why.empty()) return why;
    stage = tmp / "unit"; fs::create_directories(stage, e); fs::rename(at, stage / it.folder, e);
    return e ? "its package could not be put in its place" : "";
}
inline std::string OwnPackage(const fs::path& root, std::span<const Item> cat, const Item& own, const fs::path& tmp, Fetch& fetch, std::vector<Pinned>& members) {
    JValue b; Release rel;
    if (const std::string why = SignedList(CopyAt(root, cat), tmp, fetch, b, rel); !why.empty()) return why;
    const std::string version = ManifestValue(root / own.folder, "version");
    const ReleaseComponent* c = rel.find(own.id, ManifestValue(root / own.folder, "vendor"));
    if (!c || c->version != version || !update::EqI(c->sha256, ManifestValue(root / own.folder, "package-sha256"))) return "release " + rel.tag + " does not list the installed " + own.id + " (" + version + ")";
    for (Pinned& p : members) { p.url = ResolveUrl(b.str("list"), rel, c->url); p.archive = c->sha256; p.from = "*" + p.from; }
    return "";
}
} }  // namespace pm::components
